#include "race_session.h"
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <new>
#include <pthread.h>
#include <semaphore.h>
#include <sstream>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// Всё синхронизируется через PROCESS_SHARED примитивы — они работают между разными процессами, а не потоками.
struct SharedBlock {
    unsigned int magic;              // маркер «блок инициализирован» (защита от чтения до init)
    pthread_mutex_t stateMutex;      // защита state (единая точка правды)
    pthread_mutex_t consoleMutex;    // сериализует вывод в общий терминал
    pthread_cond_t startEvent;       // сигнал «гонка стартовала / остановлена» для ожидающих лошадей
    pthread_cond_t finishEvent;      // сигнал «кто-то финишировал / остановлено» для ожидающих
    sem_t admission;                 // считающий семафор допуска
    RaceState state;                 // сами данные гонки (позиции, pid, флаги)
};

namespace {
constexpr unsigned int MAGIC = 0x52414335; // "RAC5"

// RAII-обёртка над pthread_mutex_t: захват в конструкторе, освобождение в деструкторе.
class Guard {
public:
    explicit Guard(pthread_mutex_t& mutex) : mutex_(mutex) {
        if (pthread_mutex_lock(&mutex_) != 0)
            throw std::runtime_error("cannot lock shared mutex");
    }
    ~Guard() { pthread_mutex_unlock(&mutex_); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
private:
    pthread_mutex_t& mutex_;
};

// Строит путь к mmap-файлу.имя сессии 
// добавляет uid — чтобы разные пользователи не пересекались.
std::string pathFor(const std::string& name) {
    if (name.empty() || name.size() > 40)
        throw std::invalid_argument("session name must contain 1..40 characters");
    for (char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            throw std::invalid_argument("invalid session name");
    return "/tmp/lab5_race_" + std::to_string(getuid()) + "_" + name;
}

// Превращает ненулевой код pthread_* / sem_* в исключение с осмысленным текстом.
void check(int code, const char* text) {
    if (code != 0) throw std::runtime_error(text);
}
}

// Открывает (или создаёт) файл, отображает его в память и кладёт указатель в block_.
// create=true  — мы владелец сессии (O_CREAT|O_EXCL — «уже существует» = ошибка).
// create=false — подключаемся к существующей сессии.
// Флаги: O_CLOEXEC (не течёт в exec), O_NOFOLLOW (не идём по симлинкам), 0600 (только владелец).
void RaceSession::map(const std::string& name, bool create) {
    path_ = pathFor(name);
    const int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | (create ? O_CREAT | O_EXCL : 0);
    fd_ = open(path_.c_str(), flags, 0600);
    if (fd_ < 0)
        throw std::runtime_error(create ? "session already exists or cannot be created" :
                                           "console is not running; start race_console first");
    owner_ = create;
    if (create && ftruncate(fd_, sizeof(SharedBlock)) != 0)
        throw std::runtime_error("cannot resize mapping file");
    // Проверяем, что размер файла совпадает с ожидаемой структурой (защита от чужих файлов).
    struct stat info{};
    if (fstat(fd_, &info) != 0 || info.st_size != sizeof(SharedBlock))
        throw std::runtime_error("invalid shared mapping");
    void* memory = mmap(nullptr, sizeof(SharedBlock), PROT_READ | PROT_WRITE,
                        MAP_SHARED, fd_, 0);
    if (memory == MAP_FAILED) throw std::runtime_error("mmap failed");
    block_ = static_cast<SharedBlock*>(memory);
    // Плейсмент-new: корректно «обнулить» блок перед инициализацией примитивов.
    if (create) ::new (memory) SharedBlock{};
}

// Конструктор ВЛАДЕЛЬЦА (пульт). Создаёт сессию и инициализирует все
// PROCESS_SHARED примитивы синхронизации. До конца инициализации magic=0 —
// клиенты по нему поймут, что блок ещё не готов.
RaceSession::RaceSession(const std::string& name, int lanes, int length, bool plain) {
    try {
        if (lanes < 1 || lanes > MAX_LANES || length < 1 || length > MAX_LENGTH)
            throw std::invalid_argument("invalid race dimensions");
        map(name, true);

        // Порядок важен: сначала обнуляем состояние и magic, потом инициализируем примитивы,
        // и только в самом конце ставим magic=MAGIC — «сессия готова».
        block_->magic = 0;
        block_->state = RaceState{};

        // Мьютексы: PTHREAD_PROCESS_SHARED — чтобы их можно было брать из разных процессов.
        pthread_mutexattr_t ma;
        check(pthread_mutexattr_init(&ma), "mutex attribute init failed");
        check(pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED), "shared mutex unavailable");
        check(pthread_mutex_init(&block_->stateMutex, &ma), "state mutex init failed");
        check(pthread_mutex_init(&block_->consoleMutex, &ma), "console mutex init failed");
        pthread_mutexattr_destroy(&ma);

        // Условные переменные (события старта/финиша) — тоже PROCESS_SHARED.
        pthread_condattr_t ca;
        check(pthread_condattr_init(&ca), "event attribute init failed");
        check(pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED), "shared event unavailable");
        check(pthread_cond_init(&block_->startEvent, &ca), "start event init failed");
        check(pthread_cond_init(&block_->finishEvent, &ca), "finish event init failed");
        pthread_condattr_destroy(&ca);

        // Семафор допуска: начальное значение = число дорожек, означает «сколько ещё можно admit».
        check(sem_init(&block_->admission, 1, lanes), "semaphore init failed");

        // Заполняем статические параметры гонки.
        auto& state = block_->state;
        state.consolePid = getpid(); state.lanes = lanes; state.length = length;
        state.plain = plain;

        // Запоминаем, куда писать вывод. Если stdout — tty, запомним его; иначе /proc/self/fd/1.
        // Клиенты откроют этот путь и будут писать в тот же терминал, что и пульт.
        const char* tty = ttyname(STDOUT_FILENO);
        const std::string console = tty ? tty : "/proc/" + std::to_string(getpid()) + "/fd/1";
        if (console.size() >= sizeof(state.consolePath)) throw std::runtime_error("console path too long");
        std::strcpy(state.consolePath, console.c_str());

        consoleFd_ = dup(STDOUT_FILENO);
        if (consoleFd_ < 0) throw std::runtime_error("cannot open console");

        block_->magic = MAGIC; // публикуем «готово» в самом конце
    } catch (...) { cleanup(); throw; }
}

// Конструктор КЛИЕНТА (лошадь). Подключается к уже созданной сессии,
// проверяет magic и открывает общий терминал на запись.
RaceSession::RaceSession(const std::string& name) {
    try {
        map(name, false);
        if (block_->magic != MAGIC) throw std::runtime_error("console is not initialized yet");
        const auto state = snapshot();
        consoleFd_ = open(state.consolePath, O_WRONLY | O_CLOEXEC | O_APPEND);
        if (consoleFd_ < 0) throw std::runtime_error("cannot attach to the common console");
    } catch (...) { cleanup(); throw; }
}

RaceSession::~RaceSession() { cleanup(); }

// Освобождение ресурсов. Важные детали:
// - примитивы destroy-ит только владелец и только когда connections==0;
// - munmap и close — у всех;
// - unlink файла — только владелец (удаляет «сессию»).
void RaceSession::cleanup() {
    if (consoleFd_ >= 0) close(consoleFd_);
    if (owner_ && block_ && block_->magic == MAGIC && block_->state.connections == 0) {
        sem_destroy(&block_->admission);
        pthread_cond_destroy(&block_->startEvent);
        pthread_cond_destroy(&block_->finishEvent);
        pthread_mutex_destroy(&block_->stateMutex);
        pthread_mutex_destroy(&block_->consoleMutex);
    }
    if (block_) munmap(block_, sizeof(SharedBlock));
    if (fd_ >= 0) close(fd_);
    if (owner_) unlink(path_.c_str());
    consoleFd_ = -1; fd_ = -1; block_ = nullptr; owner_ = false;
}

// Тонкие обёртки над примитивами — единый стиль ошибок через check().
void RaceSession::lockState() { check(pthread_mutex_lock(&block_->stateMutex), "state lock failed"); }
void RaceSession::unlockState() { check(pthread_mutex_unlock(&block_->stateMutex), "state unlock failed"); }
void RaceSession::lockConsole() { check(pthread_mutex_lock(&block_->consoleMutex), "console lock failed"); }
void RaceSession::unlockConsole() { check(pthread_mutex_unlock(&block_->consoleMutex), "console unlock failed"); }
RaceState RaceSession::getStateUnlocked() const { return block_->state; }
void RaceSession::setStateUnlocked(const RaceState& state) { block_->state = state; }

// Публичный снимок состояния: копия под мьютексом — снаружи работаем с ней, не удерживая лок.
RaceState RaceSession::snapshot() { Guard guard(block_->stateMutex); return getStateUnlocked(); }

// Попытка занять дорожку.
// 1) sem_trywait ограничивает число одновременных участников числом дорожек;
// 2) под мьютексом ищем свободную дорожку, помечаем занятой и ++connections.
// Возвращает индекс дорожки или -1 (мест нет / гонка уже идёт).
int RaceSession::join() {
    // sem_trywait admits no more processes than the number of tracks.
    if (sem_trywait(&block_->admission) != 0) {
        if (errno == EAGAIN) return -1;
        throw std::runtime_error("semaphore wait failed");
    }
    Guard guard(block_->stateMutex);
    auto state = getStateUnlocked();
    if (!state.started && !state.stopped) {
        for (int i = 0; i < state.lanes; ++i) {
            if (!state.occupied[i]) {
                state.occupied[i] = true; state.horsePid[i] = getpid();
                state.position[i] = 0; ++state.connections;
                setStateUnlocked(state);
                return i;
            }
        }
    }
    // Не удалось присоединиться — «возвращаем» слот в семафор.
    sem_post(&block_->admission);
    return -1;
}

// Освобождает дорожку и уменьшает connections. Всегда парна к join().
void RaceSession::leave(int lane) {
    Guard guard(block_->stateMutex);
    auto state = getStateUnlocked();
    if (lane >= 0 && lane < state.lanes && state.occupied[lane]) {
        state.occupied[lane] = false; --state.connections;
        setStateUnlocked(state);
        sem_post(&block_->admission); // возвращаем слот
    }
}

// Запуск гонки.
// Автостарт: все дорожки заняты (connections == lanes).
// force: ручной старт с пульта — раньше полного набора.
// Возвращает true только в момент фактического перехода WAITING → RUNNING.
bool RaceSession::start(bool force) {
    Guard guard(block_->stateMutex);
    auto state = getStateUnlocked();
    if (state.started || state.stopped || state.connections == 0 ||
        (!force && state.connections != state.lanes)) return false;
    state.started = true; setStateUnlocked(state);
    pthread_cond_broadcast(&block_->startEvent); // будим всех ожидающих лошадей
    return true;
}

// Лошадь ждёт старта (или остановки). Возвращает false, если гонку остановили.
bool RaceSession::waitStart() {
    Guard guard(block_->stateMutex);
    while (!block_->state.started && !block_->state.stopped)
        check(pthread_cond_wait(&block_->startEvent, &block_->stateMutex), "start event wait failed");
    return !block_->state.stopped;
}

// Шаг лошади вперёд. Под мьютексом: проверяем допустимость, ++position,
// и если дошли до length — фиксируем победителя и будим finishEvent.
// Возвращает false, если шаг невозможен (гонка не идёт/закончилась/дорожка свободна).
bool RaceSession::advance(int lane) {
    Guard guard(block_->stateMutex);
    auto state = getStateUnlocked();
    if (!state.started || state.stopped || state.winner >= 0 || lane < 0 || lane >= state.lanes ||
        !state.occupied[lane]) return false;
    ++state.position[lane];
    if (state.position[lane] >= state.length) {
        // Selection and notification are atomic under the same mutex.
        state.winner = lane;
        pthread_cond_broadcast(&block_->finishEvent);
    }
    setStateUnlocked(state);
    return true;
}

// Остановить гонку (по команде 'q' с пульта). Будим всех ожидающих —
// они увидят stopped и завершатся.
void RaceSession::stop() {
    Guard guard(block_->stateMutex);
    block_->state.stopped = true;
    pthread_cond_broadcast(&block_->startEvent);
    pthread_cond_broadcast(&block_->finishEvent);
}

// Ждать финиша/остановки не дольше `milliseconds`.
// Возвращает true, если дождались (победитель или stopped), false при таймауте.
// Используется в цикле отрисовки пульта и в цикле бега лошади как «sleep + проверка события».
bool RaceSession::waitFinish(int milliseconds) {
    Guard guard(block_->stateMutex);
    // Абсолютный дедлайн для pthread_cond_timedwait.
    timespec deadline{};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += milliseconds / 1000;
    deadline.tv_nsec += (milliseconds % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) { ++deadline.tv_sec; deadline.tv_nsec -= 1000000000L; }
    while (!block_->state.stopped && block_->state.winner < 0) {
        const int code = pthread_cond_timedwait(&block_->finishEvent, &block_->stateMutex, &deadline);
        if (code == ETIMEDOUT) return false;
        check(code, "finish event wait failed");
    }
    return true;
}

// Низкоуровневая запись в общий терминал. Цикл — на случай частичной записи/EINTR.
void RaceSession::writeConsole(const std::string& text) {
    std::size_t written = 0;
    while (written < text.size()) {
        const auto count = write(consoleFd_, text.data() + written, text.size() - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw std::runtime_error("common console write failed");
        written += static_cast<std::size_t>(count);
    }
}

// Публичное сообщение: сериализуем вывод через consoleMutex, чтобы строки разных процессов не перемешивались.
void RaceSession::message(const std::string& text) {
    Guard guard(block_->consoleMutex);
    writeConsole(text + "\n");
}

// Перерисовка одной лошади 
// В plain-режиме ничего не рисуем — только текстовые сообщения.
void RaceSession::drawHorse(int lane) {
    const auto state = snapshot();
    if (state.plain || lane < 0 || lane >= state.lanes) return;
    std::ostringstream out;
    out << "\033[" << lane + 4 << ";1H\033[2K" << lane + 1 << " |";
    for (int i = 0; i <= state.length; ++i)
        out << (i == state.position[lane] ? 'H' : '.');
    out << "| PID=" << state.horsePid[lane];
    Guard guard(block_->consoleMutex); // один writer в терминал одновременно
    writeConsole(out.str());
}

// Полная перерисовка пульта: заголовок, время/статус, подсказка 
// Тоже под consoleMutex — не смешивается с drawHorse других процессов.
void RaceSession::drawConsole(double seconds, bool initial) {
    const auto state = snapshot();
    if (state.plain) return;
    std::ostringstream out;
    if (initial) out << "\033[2J\033[H"; // очистить экран и в угол
    out << "\033[1;1H\033[2KRACE  PID=" << state.consolePid
        << "  connected=" << state.connections << '/' << state.lanes;
    out << "\033[2;1H\033[2KTime: " << std::fixed << std::setprecision(2) << seconds
        << " s  " << (state.stopped ? "FINISHED" : state.started ? "RUNNING" : "WAITING");
    out << "\033[3;1H\033[2KEnter: start early; q + Enter: stop";
    if (initial)
        for (int lane = 0; lane < state.lanes; ++lane)
            out << "\033[" << lane + 4 << ";1H" << lane + 1 << " |"
                << std::string(state.length + 1, '.') << "|";
    out << "\033[" << state.lanes + 5 << ";1H";
    Guard guard(block_->consoleMutex);
    writeConsole(out.str());
}