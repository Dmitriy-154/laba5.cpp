#include "options.h"
#include "race_state.h"
#include <stdexcept>
#include <string>

namespace {
// Преобразует строку в int и требует, чтобы она была ЦЕЛИКОМ числом
int number(const std::string& text) {
    std::size_t end = 0;
    int result = std::stoi(text, &end);
    if (end != text.size())
        throw std::invalid_argument("integer expected: " + text);
    return result;
}
}

// Разбор argv в структуру Options. Флаг console разделяет две роли:
//   console=true  — режим «пульта»: принимает --plain, --lanes, --length;
//   console=false — режим участника: принимает --delay min max.
// Общий для обоих режимов параметр — --session.
Options parseOptions(int argc, char* argv[], bool console) {
    Options result;
    for (int i = 1; i < argc; ++i) {                 // argv[0] — имя программы, пропускаем
        const std::string key = argv[i];
        if (key == "--plain" && console) {
            result.plain = true;                     // флаг без значения
        } else if (key == "--delay" && !console && i + 2 < argc) {
            // Два аргумента подряд: min и max задержки (мс). ++i съедает значение.
            result.minDelay = number(argv[++i]);
            result.maxDelay = number(argv[++i]);
        } else if (key == "--session" && i + 1 < argc) {
            result.session = argv[++i];              // имя/путь сессии
        } else if (key == "--lanes" && console && i + 1 < argc) {
            result.lanes = number(argv[++i]);        // число дорожек (только для пульта)
        } else if (key == "--length" && console && i + 1 < argc) {
            result.length = number(argv[++i]);       // длина трассы (только для пульта)
        } else {
            // Неизвестный ключ, ключ не для этой роли или не хватает значения — ошибка.
            throw std::invalid_argument("unknown or incomplete option: " + key);
        }
    }
    // Финальная валидация всех полей: диапазоны и согласованность min/max.
    if (result.lanes < 1 || result.lanes > MAX_LANES ||
        result.length < 1 || result.length > MAX_LENGTH ||
        result.minDelay < 1 || result.maxDelay > 10000 ||
        result.maxDelay < result.minDelay)
        throw std::invalid_argument("lanes: 1..8; length: 1..60; delay: 1..10000 ms");
    return result;
}