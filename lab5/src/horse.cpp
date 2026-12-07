#include "horse.h"
#include "race_session.h"
#include <chrono>
#include <random>
#include <unistd.h>

// Конструктор только сохраняет опции (min/max задержки, режим отображения, имя сессии).
Horse::Horse(const Options& options) : options_(options) {}

int Horse::run() {
    // Подключаемся к общей гонке (RaceSession — RAII-обёртка над разделяемым состоянием).
    RaceSession race(options_.session);
    // Пытаемся занять дорожку. join() возвращает номер дорожки или <0, если мест нет / гонка уже началась.
    const int lane = race.join();
    if (lane < 0) {
        // Присоединиться не удалось — сообщаем и выходим со специальным кодом 2
        race.message("ADMISSION DENIED: tracks full or race already started");
        return 2;
    }
    try {
        // В «plain»-режиме печатаем строку о подключении (lane + 1 — для человека, pid — для отладки).
        if (race.snapshot().plain)
            race.message("JOIN lane=" + std::to_string(lane + 1) + " pid=" + std::to_string(getpid()));
        // Рисуем лошадь на стартовой позиции.
        race.drawHorse(lane);

        // Ждём стартового сигнала; если гонка отменена/не стартовала — просто уходим.
        if (race.waitStart()) {
            // Сид ГПСЧ = pid ^ текущее время → у каждого процесса своя случайная последовательность.
            const auto seed = static_cast<unsigned int>(getpid()) ^
                static_cast<unsigned int>(std::chrono::steady_clock::now().time_since_epoch().count());
            std::mt19937 random(seed);
            std::uniform_int_distribution<int> delay(options_.minDelay, options_.maxDelay);

            // Основной цикл: спим случайно, затем пытаемся продвинуть лошадь на шаг.
            // waitFinish возвращает true, когда кто-то финишировал (в т.ч. мы) — тогда выходим из цикла.
            while (!race.waitFinish(delay(random))) {
                if (!race.advance(lane)) break; // не удалось продвинуться (финиш/конфликт) — тоже выходим
                race.drawHorse(lane);           // перерисовываем позицию
            }
        }
        // Покидаем дорожку (освобождаем место для других / фиксируем результат).
        race.leave(lane);
    } catch (...) {
        // Гарантированная очистка при любом исключении — иначе дорожка останется занятой.
        race.leave(lane);
        throw; // пробрасываем наверх, чтобы main напечатал ERROR и вернул 1
    }
    return 0; 
}