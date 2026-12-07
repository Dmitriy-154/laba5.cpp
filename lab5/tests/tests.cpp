#include "race_session.h"
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
int passed = 0;                                   // счётчик успешных проверок
std::string base = "test_" + std::to_string(getpid()); // уникальный префикс для имён/логов этого теста

// Проверка условия: не выполнилось — исключение (обрывает тест), выполнилось — ++passed.
void check(bool condition, const char* name) {
    if (!condition) throw std::runtime_error(name);
    ++passed;
}

// Используется для асинхронных сценариев
// (готовность пульта, подключение лошадей, завершение дочерних процессов).
void until(const std::function<bool()>& predicate) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > end) throw std::runtime_error("test timeout");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// Читает весь файл целиком (используется для лога дочернего процесса).
std::string readFile(const std::string& path) {
    std::ifstream in(path); std::ostringstream text; text << in.rdbuf(); return text.str();
}

// RAII-обёртка над дочерним процессом: fork+exec, stdin через pipe (чтобы слать команды),
// stdout/stderr — в лог-файл. В деструкторе — SIGKILL + waitpid + unlink лога,
// чтобы не оставлять зомби и мусор даже при провале теста.
class Child {
public:
    Child(const std::vector<std::string>& arguments, const std::string& suffix)
        : log("/tmp/" + base + "_" + suffix + ".log") {
        int pipefd[2];
        if (pipe2(pipefd, O_CLOEXEC) != 0) throw std::runtime_error("pipe failed");
        pid = fork();
        if (pid == 0) {
            // Ребёнок: stdin из pipe, stdout/stderr в лог; затем exec.
            dup2(pipefd[0], STDIN_FILENO); close(pipefd[0]); close(pipefd[1]);
            const int output = open(log.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_APPEND, 0600);
            dup2(output, STDOUT_FILENO); dup2(output, STDERR_FILENO); close(output);
            std::vector<char*> argv;
            for (const auto& word : arguments) argv.push_back(const_cast<char*>(word.c_str()));
            argv.push_back(nullptr);
            execv(argv[0], argv.data());
            _exit(127); // exec не удался
        }
        close(pipefd[0]); input = pipefd[1];
        if (pid < 0) throw std::runtime_error("fork failed");
    }
    ~Child() {
        if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, nullptr, 0); }
        if (input >= 0) close(input);
        unlink(log.c_str());
    }
    Child(const Child&) = delete;
    Child& operator=(const Child&) = delete;

    // Отправить строку в stdin ребёнка (команды 'q', '\n' и т.п.).
    void send(const std::string& text) {
        if (write(input, text.data(), text.size()) != static_cast<ssize_t>(text.size()))
            throw std::runtime_error("test input failed");
    }

    // Дождаться завершения (в пределах таймаута) и вернуть код выхода.
    // 128 — если процесс убит сигналом (условный код).
    int finish() {
        int status = 0;
        until([&] { const auto done = waitpid(pid, &status, WNOHANG);
                    if (done == pid) { pid = -1; return true; } return false; });
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
    }
    std::string text() const { return readFile(log); }
    std::string log;
private:
    pid_t pid = -1;
    int input = -1;
};

// Собирают argv для запуска реальных бинарей в режиме --plain (текстовый вывод).
std::vector<std::string> host(const std::string& session, const std::string& lanes, const std::string& length) {
    return {"./build/race_console", "--session", session, "--lanes", lanes, "--length", length, "--plain"};
}
std::vector<std::string> horse(const std::string& session, const std::string& delay = "2") {
    return {"./build/horse", "--session", session, "--delay", delay, delay};
}

// Ждёт появления "READY" в логе пульта — значит, сессия создана и готова принимать лошадей.
void ready(Child& process) { until([&] { return process.text().find("READY") != std::string::npos; }); }

// Подключается к сессии и ждёт, пока число connections станет равным count
// (то есть нужное число лошадей реально заняли дорожки).
void connected(const std::string& name, int count) {
    RaceSession session(name);
    until([&] { return session.snapshot().connections == count; });
}
}

int main() {
    try {
        //Unit-тест библиотеки RaceSession
        const std::string unit = base + "_unit";
        {
            RaceSession state(unit, 2, 3, true); // создаём сессию как владелец
            check(state.snapshot().consolePid == getpid(), "shared console PID");
            check(!state.start(false), "cannot start empty race");           // пустую гонку не стартовать
            state.lockState();
            auto all = state.getStateUnlocked(); all.position[0] = 1;
            state.setStateUnlocked(all); all = state.getStateUnlocked();
            state.unlockState();
            check(all.position[0] == 1 && all.length == 3, "library reads and writes complete state");

            state.lockConsole(); state.unlockConsole();                       // просто проверяем лок

            // join/leave/семафор: 2 дорожки => не больше 2 участников.
            check(state.join() == 0, "first free track");
            check(!state.start(false), "automatic start waits for full grid");
            check(state.join() == 1, "second free track");
            check(state.join() == -1, "semaphore denies third participant");
            check(state.snapshot().connections == 2, "connection counter");
            state.leave(0);
            check(state.snapshot().connections == 1 && state.join() == 0, "track and semaphore released");

            // Автостарт при заполненной сетке; события старта/финиша «липкие» (флаг сохраняется).
            check(state.start(false), "automatic start after all tracks occupied");
            check(state.waitStart(), "start event flag persists");
            for (int i = 0; i < 3; ++i) state.advance(0);
            check(state.snapshot().winner == 0, "finish selects winner");
            check(!state.advance(1), "another horse cannot overwrite winner");
            check(state.waitFinish(1), "finish event flag persists");

            state.stop(); check(state.snapshot().stopped, "stop flag broadcast");
            state.leave(0); state.leave(1);
            check(state.snapshot().connections == 0, "all connections released");
        }
        // После выхода из блока деструктор владельца должен удалить файл сессии.
        const std::string file = "/tmp/lab5_race_" + std::to_string(getuid()) + "_" + unit;
        check(access(file.c_str(), F_OK) != 0, "mapping removed by owner");

        //автостарт с тремя реальными процессами-лошадьми
        {
            const auto name = base + "_auto";
            Child server(host(name, "3", "5"), "auto_host"); ready(server);
            Child a(horse(name), "auto_a"), b(horse(name), "auto_b"), c(horse(name), "auto_c");
            check(a.finish() == 0 && b.finish() == 0 && c.finish() == 0, "three real horse processes");
            check(server.finish() == 0, "host terminates after finish");
            const auto text = server.text();
            check(text.find("START automatic") != std::string::npos, "real automatic start");
            // Ровно одно сообщение WINNER (не два и не ноль).
            check(text.find("WINNER lane=") != std::string::npos &&
                  text.find("WINNER lane=", text.find("WINNER lane=") + 1) == std::string::npos,
                  "exactly one winner notification");
            check(text.find("FINISHED connections=0") != std::string::npos, "host waits for disconnection");
        }

        //ручной старт по Enter при неполной сетке
        {
            const auto name = base + "_manual";
            Child server(host(name, "3", "4"), "manual_host"); ready(server);
            Child a(horse(name), "manual_a"); connected(name, 1);
            server.send("\n"); // Enter = "start early"
            check(a.finish() == 0 && server.finish() == 0, "manual race completes");
            check(server.text().find("START manual") != std::string::npos, "Enter starts incomplete grid");
        }

        //полная сетка + лишняя лошадь + остановка 'q'
        {
            const auto name = base + "_full";
            Child server(host(name, "2", "60"), "full_host"); ready(server);
            Child a(horse(name, "1000"), "full_a"), b(horse(name, "1000"), "full_b"); // медленные
            connected(name, 2);
            Child extra(horse(name), "full_extra");
            check(extra.finish() == 2, "extra process denied admission");        // код 2 = отказ
            server.send("q\n");
            check(a.finish() == 0 && b.finish() == 0 && server.finish() == 0, "stop wakes running horses");
            check(server.text().find("STOPPED by user; no winner") != std::string::npos, "user stop has no winner");
        }

        //'q' будит лошадь, ожидающую старта; второй пульт отклоняется
        {
            const auto name = base + "_waiting";
            Child server(host(name, "3", "5"), "waiting_host"); ready(server);
            Child a(horse(name), "waiting_a"); connected(name, 1);
            Child duplicate(host(name, "3", "5"), "duplicate");
            check(duplicate.finish() == 1, "duplicate host rejected");           // O_EXCL в деле
            server.send("q\n");
            check(a.finish() == 0 && server.finish() == 0, "stop wakes horse waiting for start");
            check(server.text().find("FINISHED connections=0") != std::string::npos, "waiting horse disconnects");
        }

        //Негативные сценарии: некорректный ввод/отсутствие пульта
        {
            Child missing(horse(base + "_absent"), "missing");
            check(missing.finish() == 1, "horse without console rejected");
            Child bad({"./build/race_console", "--lanes", "0"}, "bad");
            check(bad.finish() == 1, "invalid dimensions rejected");
            Child badDelay({"./build/horse", "--delay", "9", "2"}, "bad_delay");
            check(badDelay.finish() == 1, "invalid delay interval rejected");   // max < min
        }

        std::cout << "Checks passed: " << passed << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}