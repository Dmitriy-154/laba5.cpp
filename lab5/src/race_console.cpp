#include "race_console.h"
#include "race_session.h"
#include <chrono>
#include <poll.h>
#include <string>
#include <unistd.h>

// Конструктор только сохраняет опции (сессия, lanes, length, plain).
RaceConsole::RaceConsole(const Options& options) : options_(options) {}

int RaceConsole::run() {
    // Создаём/подключаемся к разделяемой сессии и сразу инициализируем её параметрами
    // (пульт — «владелец» сессии: он задаёт число дорожек, длину трассы и режим plain).
    RaceSession race(options_.session, options_.lanes, options_.length, options_.plain);
    // В plain-режиме печатаем служебную строку готовности (для скриптов/тестов).
    if (options_.plain)
        race.message("READY session=" + options_.session + " pid=" + std::to_string(getpid()));
    // Первичная отрисовка пульта (нулевое время).
    race.drawConsole(0, true);

    bool inputOpen = true;   // stdin ещё читаем 
    std::string input;       // накапливаем введённую строку до '\n'
    auto began = std::chrono::steady_clock::now(); // момент старта для секундомера
    bool running = false;    // гонка уже стартовала?
    double elapsed = 0;      // прошедшее время в секундах

    for (;;) {
        auto state = race.snapshot();          // атомарный снимок общего состояния
        if (state.winner >= 0) { race.stop(); break; } // кто-то финишировал — завершаем гонку
        if (state.stopped) break;              // сессия уже остановлена (например, другим процессом)

        bool force = false; // ручной старт
        bool quit = false;  // команда 'q' — выйти

        // Неблокирующая проверка stdin (0 мс таймаут) — не тормозим цикл отрисовки.
        pollfd keyboard{STDIN_FILENO, POLLIN, 0};
        if (inputOpen && poll(&keyboard, 1, 0) > 0) {
            char buffer[128];
            const auto count = read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count <= 0) inputOpen = false; // EOF/ошибка — больше не читаем
            for (ssize_t i = 0; i < count; ++i) {
                const char c = buffer[i];
                if (c == '\n') {
                    // По Enter интерпретируем накопленную строку как команду.
                    if (input == "q" || input == "Q") quit = true;
                    else if (input.empty() || input == "start") force = true; // пустой Enter = "start"
                    input.clear();
                } else if (c != '\r' && input.size() < 32) {
                    input += c; // копим символы, ограничивая буфер
                }
            }
        }
        if (quit) { race.stop(); break; } // 'q' — остановить гонку и выйти

        // race.start(force): либо сработает автоматический старт (когда все подключились),
        // либо по нашей команде 'start'/Enter. Возвращает true в момент фактического старта.
        if (race.start(force)) {
            began = std::chrono::steady_clock::now(); running = true;
            if (options_.plain) race.message(force ? "START manual" : "START automatic");
        }

        // Пока гонка идёт — обновляем секундомер.
        if (running)
            elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();

        // Перерисовка пульта и небольшая пауза (~40 мс), чтобы не жечь CPU.
        race.drawConsole(elapsed);
        race.waitFinish(40);
    }

    // Фиксируем финальное время (если гонка вообще стартовала).
    if (running)
        elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();

    // Ждём, пока все участники отсоединятся (leave() у каждого уменьшит connections).
    // Иначе финальный снимок может быть неполным.
    while (race.snapshot().connections != 0) {
        poll(nullptr, 0, 10);
    }

    // Финальная отрисовка и итоговые сообщения.
    const auto final = race.snapshot();
    race.drawConsole(elapsed);
    if (!options_.plain) race.message(""); // отделяем финальный блок пустой строкой
    if (final.winner >= 0)
        race.message("WINNER lane=" + std::to_string(final.winner + 1) +
                     " pid=" + std::to_string(final.horsePid[final.winner]));
    else
        race.message("STOPPED by user; no winner");
    race.message("FINISHED connections=" + std::to_string(final.connections));
    return 0;
}