#include "horse.h"
#include "options.h"
#include "participant.h"
#include <exception>
#include <iostream>
#include <memory>

int main(int argc, char* argv[]) {
    try {
        // Разбор аргументов командной строки (false = не печатать справку при ошибке)
        // и создание участника-лошади через unique_ptr на базовый интерфейс Participant.
        std::unique_ptr<Participant> participant =
            std::make_unique<Horse>(parseOptions(argc, argv, false));
        return participant->run();
    } catch (const std::exception& error) {
        // Централизованная обработка ошибок (парсинг опций, создание, run) 
        // сообщение в stderr и код возврата 1.
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}