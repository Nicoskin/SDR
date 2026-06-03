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

### Диалог двух экземпляров без эфира (UDP)

Окно 1 (Алиса) и окно 2 (Боб) на одном ПК — порты rx/tx зеркальны:
```bash
./build/sdr transport=udp phy=ofdm udp.rx_port=52000 udp.tx_port=52001 chat.nickname=alice crypto.type=aes crypto.key=secret
./build/sdr transport=udp phy=ofdm udp.rx_port=52001 udp.tx_port=52000 chat.nickname=bob   crypto.type=aes crypto.key=secret
```
В GUI: задайте параметры (или секцию UDP), нажмите «Открыть чат». Шифрование и
ключ должны совпадать у обоих. Галочка «Спектрограмма» в окне чата включает
водопад и показывает скорость.

`transport=loopback` + `phy=null|ofdm` — одиночная петля (сообщение возвращается
себе же эхом) для проверки конвейера без второго экземпляра.

### Реальный эфир на ADALM-Pluto+ (этап 4)

Подключение Pluto к WSL:
- **По USB**: в Windows-PowerShell (админ) проброс через usbipd:
  `winget install usbipd`, затем `usbipd list`, `usbipd bind --busid X-Y`,
  `usbipd attach --wsl --busid X-Y`. Проверка в WSL: `iio_info -s` и `SoapySDRUtil --find`.
- **По IP** (проще): Pluto как сетевое устройство — uri `ip:192.168.2.1`.

Запуск (одна Pluto+, петля TX→RX по эфиру/кабелю, TX и RX на одной частоте):
```bash
./build/sdr transport=pluto phy=ofdm rf.pluto_uri=ip:192.168.2.1 \
  rf.tx_freq_hz=2400000000 rf.rx_freq_hz=2400000000 chat.nickname=me
```
Два ПК с двумя Pluto: у каждого `rf.tx_freq_hz`=частота передачи, `rf.rx_freq_hz`=
частота приёма соседа (зеркально). Частоту/полосу/усиление можно менять в GUI.
Драйвер `plutosdr` должен быть в `SoapySDRUtil --find` (ставится из сабмодуля
`thirdparty/SoapyPlutoSDR`).

## Статус (этапы)

- [x] Этап 1 — каркас: RuntimeConfig+INI, GUI, `IPhy`/`ISampleIO`, LoopbackIO, NullPhy
- [x] Этап 2 — порт OFDM в `lib/` (fft, qam, PSS/SSS/пилоты, ofdm mod/demod, freq sync) под `OfdmParams`; `OfdmPhy` + `SlotFramer` (длина+CRC32). Round-trip BER=0 на loopback @128/QPSK
- [x] Этап 3 — MAC+ARQ (seq/ACK/ретрансмит/дедуп), шифрование (XOR + AES-128-CTR, без внешних либ, AES сверен с FIPS-197), `UdpIO` (диалог двух экземпляров без эфира), спектрограмма-водопад (ImPlot) + скорость в окне чата. Сквозной тест UDP+OFDM+MAC+AES+ARQ — PASS
- [x] Этап 4 — `PlutoIO` (SoapySDR, полный дуплекс TX/RX через поток-насос, CS16, OFDM-масштаб 2^14 пишется напрямую в int16). Графа ошибок проверена (нет устройства → понятное сообщение, без падения). Требует подключённой Pluto+ для эфирного теста.
- [x] Этап 5 — LoRa (CSS): `lib/lora` (преамбула up-chirp, sync word, SFD down-chirp, символы=циклически сдвинутые чирпы по SF бит, CRC16) + `LoraPhy`. Несовместим с Semtech (свой sync, без whitening/interleaving/Hamming). Round-trip и сквозной чат (MAC+AES+ARQ) — PASS
- [ ] Этап 6 — SC-OFDM и MIMO 2x2
