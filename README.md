# SDR — Модульный приёмопередатчик

Модульный приёмопередатчик для ADALM-Pluto+ с GUI-чатом (ImGui), спектрограммой
и сменными физическими уровнями (OFDM / SC-OFDM / LoRa). Сборка — WSL Ubuntu.

## Архитектура

```
UI (ImGui+ImPlot)  <->  очереди  <->  Radio worker
                                          │
                          ┌───────────────┼────────────────┐
                          │ IPhy          │ ISampleIO       │
                          │ NullPhy       │ LoopbackIO      │
                          │ OfdmPhy*      │ UdpIO*          │
                          │ ScOfdmPhy*    │ PlutoIO*        │
                          │ LoraPhy*      │ (*следующие этапы)
```

Все параметры (частота, полоса, модуляция, шифрование, режим) — в `RuntimeConfig`,
который грузится из INI-файла и редактируется в GUI в рантайме (замена compile-time
`#define`).

## Структура

| Путь | Назначение |
|------|-----------|
| `include/core`, `src/core` | RuntimeConfig, INI-парсер, очереди, AppContext |
| `include/phy`, `src/phy` | интерфейс `IPhy` и реализации (пока `NullPhy`) |
| `include/transport`, `src/transport` | интерфейс `ISampleIO` и реализации (пока `LoopbackIO`) |
| `include/radio`, `src/radio` | поток радио (приём/передача, метрики) |
| `include/ui`, `src/ui` | GUI (чат, настройки, статус/спектр) |
| `lib/` | DSP-модули (OFDM/QAM/LoRa) — добавляются на этапах 2/5 |
| `config/default.ini` | конфиг по умолчанию |
| `thirdparty/` | сабмодули: SoapySDR, libiio, libad9361, SoapyPlutoSDR, imgui, implot |

## Сборка (WSL Ubuntu)

```bash
git submodule update --init --recursive
# зависимости: см. процедуру из репозитория sdrLessons (SoapySDR -> libiio ->
# libad9361 -> SoapyPlutoSDR), плюс apt: build-essential cmake libsdl2-dev
# libgl1-mesa-dev libglew-dev libfftw3-dev

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
```

SoapySDR и FFTW3 подключаются автоматически, если установлены (для этапа 1 не
обязательны). Если сборка ImPlot конфликтует с ImGui — соберите с `-DWITH_IMPLOT=OFF`.

## Запуск

```bash
./build/sdr                                  # дефолты из config/default.ini (loopback)
./build/sdr config/default.ini               # явный конфиг
./build/sdr transport=pluto rf.pluto_uri=usb:1.4.5 chat.nickname=alice
```

Запустите два экземпляра для чата. На этапе 1 доступен только `transport=loopback`
+ `phy=null` (демонстрация конвейера: отправленное сообщение возвращается петлёй).

## Статус (этапы)

- [x] Этап 1 — каркас: RuntimeConfig+INI, GUI, `IPhy`/`ISampleIO`, LoopbackIO, NullPhy
- [x] Этап 2 — порт OFDM в `lib/` (fft, qam, PSS/SSS/пилоты, ofdm mod/demod, freq sync) под `OfdmParams`; `OfdmPhy` + `SlotFramer` (длина+CRC32). Round-trip BER=0 на loopback @128/QPSK
- [ ] Этап 3 — MAC+ARQ+шифрование, чат-UI, спектрограмма, UdpIO
- [ ] Этап 4 — PlutoIO (SoapySDR) + timestamped TDD на одной Pluto+
- [ ] Этап 5 — LoRa (CSS)
- [ ] Этап 6 — SC-OFDM и MIMO 2x2
