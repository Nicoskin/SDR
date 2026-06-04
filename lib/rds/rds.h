#ifndef SDR_LIB_RDS_H
#define SDR_LIB_RDS_H

#include <string>
#include <vector>

namespace sdr {

// Потоковый RDS-декодер. Кормить окнами вещественного MPX (выход ЧМ-дискриминатора
// ДО де-эмфазиса, т.к. де-эмфазис давит 57 кГц). Накапливает имя станции (PS),
// радиотекст (RT) и PI между вызовами. Алгоритм: downconvert 57 кГц -> НЧ ->
// поиск битрейта -> biphase matched filter -> дифф. детект -> синхро блоков (26,16)
// -> группы 0A/0B (PS), 2A/2B (RT). Подтверждено на реальной станции.
class RdsDecoder {
public:
    // Обработать окно MPX (рекомендуется ~1.5–2 с) с частотой дискретизации fs.
    void decodeWindow(const std::vector<float>& mpx, double fs);

    std::string ps() const;          // имя станции (8 симв)
    std::string rt() const;          // радиотекст (до 64 симв)
    int  pi() const { return pi_; }  // PI-код (<0 если неизвестен)
    int  groups() const { return groups_; }
    bool locked() const { return locked_; }
    void reset();

private:
    char ps_[8] = {' ',' ',' ',' ',' ',' ',' ',' '};
    char rt_[64];
    bool rt_inited_ = false;
    int  rt_ab_ = -1;
    int  pi_ = -1;
    int  groups_ = 0;
    bool locked_ = false;
};

} // namespace sdr

#endif // SDR_LIB_RDS_H
