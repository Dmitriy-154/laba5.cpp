#include "options.h"
#include "race_console.h"
#include <exception>
#include <iostream>

int main(int argc, char* argv[]) {
    try {
        // Разбор аргументов командной строки (true = показать справку при ошибке)
        RaceConsole console(parseOptions(argc, argv, true));
        // Запуск основного цикла программы; возвращаемое значение — код выхода.
        return console.run();
    } catch (const std::exception& error) {
        // Любая ошибка (parseOptions или run) — выход с кодом 1.
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}