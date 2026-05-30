#ifndef SDR_CORE_INI_H
#define SDR_CORE_INI_H

#include <map>
#include <string>

namespace sdr {

// Минимальный самодостаточный INI-парсер (без внешних зависимостей).
// Поддерживает [секции], key = value, комментарии '#' и ';'.
class Ini {
public:
    // Загружает файл. Возвращает false, если файл не открылся.
    bool load(const std::string& path);

    // Сохраняет текущее содержимое в файл (для "Save" из GUI позже).
    bool save(const std::string& path) const;

    bool        has(const std::string& section, const std::string& key) const;
    std::string getString(const std::string& section, const std::string& key,
                          const std::string& def = "") const;
    int         getInt(const std::string& section, const std::string& key, int def = 0) const;
    double      getDouble(const std::string& section, const std::string& key, double def = 0.0) const;
    bool        getBool(const std::string& section, const std::string& key, bool def = false) const;

    void set(const std::string& section, const std::string& key, const std::string& value);

private:
    // section -> (key -> value)
    std::map<std::string, std::map<std::string, std::string>> data_;
};

} // namespace sdr

#endif // SDR_CORE_INI_H
