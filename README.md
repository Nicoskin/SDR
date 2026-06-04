# SDR — Модульный приёмопередатчик

Учебный программно-определяемый радиокомплекс для **ADALM-Pluto+**. Включает
GUI-чат со сменными физическими уровнями (OFDM / LoRa), шифрованием и надёжной
доставкой (ARQ), а также отдельные приложения: анализатор спектра и
**FM-радиоприёмник с декодированием RDS**. Сборка и запуск — WSL Ubuntu (GUI
через WSLg, звук через PulseAudio).

## Приложения

| Бинарник | Назначение |
|----------|-----------|
| `chat`     | GUI-чат: OFDM/LoRa, транспорт loopback/UDP/Pluto, шифр (нет/XOR/AES-128), MAC+ARQ, передача файлов, водопад-спектр |
| `spectrum` | Диагностический анализатор спектра (линия dBFS + водопад) — проверить, что Pluto принимает |
| `fm`       | FM-радиоприёмник (WBFM моно) со звуком (SDL_audio) и **живым RDS** (имя станции + радиотекст) |
| `rds_decode` | Офлайн-декодер RDS из записи IQ (`fm_capture.iq`); есть самотест `selftest` |
| `jammer`   | Генератор помех: широкополосный шум / тон / свип / много тонов (TX) |

## Возможности

- **PHY**: OFDM (порт LTE-подобного, PSS/SSS Zadoff-Chu, пилоты, частотная синхра,
  QPSK/16/64-QAM, рантайм-параметры `N_FFT`/CP/cell_id), **SC-OFDM** (DFT-spread/
  SC-FDMA — низкий PAPR) и **LoRa CSS** (преамбула up-chirp, sync word, SFD, явный
  заголовок с CRC, верификация sync word).
- **Транспорт**: `loopback` (в памяти), `udp` (два окна на одном ПК без эфира),
  `pluto` (реальный эфир, полный дуплекс; есть RX-only режим для приёмника).
- **MAC**: нумерация, ACK, ретрансмиты (selective-repeat), дедуп, фрагментация
  крупных сообщений/файлов.
- **Шифрование** (без внешних либ): XOR-гамма и AES-128-CTR (сверен с FIPS-197).
- **FM + RDS**: ЧМ-демодуляция со звуком, выбор частоты/полосы/усиления, спектр
  для поиска станций, декодер RDS (PS — имя станции, RT — радиотекст, PI-код).

## Архитектура

```
        UI (ImGui + ImPlot + SDL2)
                  │  очереди / атомики
                  ▼
            Radio worker (поток)
              │            │
        IPhy  │            │  ISampleIO
   ───────────┼─────       ┼───────────────
   NullPhy    │            │  LoopbackIO
   OfdmPhy    │  MAC+ARQ   │  UdpIO
   LoraPhy    │  + crypto  │  PlutoIO (SoapySDR)
```

Все параметры собраны в `RuntimeConfig` — грузится из INI и редактируется в GUI в
рантайме (вместо compile-time `#define`).

## Структура

| Путь | Назначение |
|------|-----------|
| `include/core`, `src/core` | RuntimeConfig, INI-парсер, очереди, AppContext |
| `include/phy`, `src/phy`   | интерфейс `IPhy` + `OfdmPhy` / `LoraPhy` / `NullPhy` |
| `include/transport`, `src/transport` | `ISampleIO` + `LoopbackIO` / `UdpIO` / `PlutoIO` |
| `include/mac`, `src/mac`   | MAC-уровень: ARQ, фрагментация |
| `include/radio`, `src/radio` | поток радио (приём/передача, метрики, спектр) |
| `include/ui`, `src/ui`     | GUI чата (настройки, чат, статус, спектр) |
| `lib/`                     | DSP: `dsp` (FFT), `qam`, `ofdm`, `lora`, `framing`, `crypto`, `rds` |
| `tools/`                   | отдельные приложения: `spectrum_probe`, `fm_radio`, `rds_decode` |
| `tests/`                   | автономные тесты (`lora_test`, `rds_lib_test`) |
| `config/default.ini`       | конфиг по умолчанию |
| `thirdparty/`              | сабмодули: SoapySDR, libiio, libad9361, SoapyPlutoSDR, imgui, implot |

## Сборка (WSL Ubuntu)

```bash
git submodule update --init --recursive
# apt: build-essential cmake g++ libsdl2-dev libgl1-mesa-dev libglew-dev \
#      libfftw3-dev libusb-1.0-0-dev libaio-dev libxml2-dev pkg-config
# SoapySDR/libiio/libad9361/SoapyPlutoSDR — собрать из thirdparty (порядок как в sdrLessons)

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

SoapySDR и FFTW3 подключаются автоматически, если найдены. ImPlot-приложения
(`spectrum`, `fm`) собираются при `-DWITH_IMPLOT=ON` (по умолчанию). Бинарники —
в `build/` (`chat`, `spectrum`, `fm`, `rds_decode`).

## Запуск

### Чат

```bash
./build/chat                                   # дефолты (loopback) из config/default.ini
# два окна на одном ПК без эфира (UDP), порты rx/tx зеркальны:
./build/chat transport=udp phy=ofdm udp.rx_port=52000 udp.tx_port=52001 chat.nickname=alice crypto.type=aes crypto.key=secret
./build/chat transport=udp phy=ofdm udp.rx_port=52001 udp.tx_port=52000 chat.nickname=bob   crypto.type=aes crypto.key=secret
# реальный эфир (одна Pluto, цифровой внутренний loopback — без кабеля):
./build/chat transport=pluto phy=lora rf.pluto_uri=ip:192.168.2.1 rf.pluto_loopback=1 \
  rf.sample_rate_hz=1e6 rf.tx_freq_hz=2.4e9 rf.rx_freq_hz=2.4e9
```

В GUI: задать параметры → «Открыть чат». Шифр и ключ должны совпадать у обоих.
Одна Pluto не открывается двумя процессами одновременно — для двух абонентов
используйте UDP либо две Pluto.

### FM-радио с RDS

```bash
./build/fm
```
«Старт» → выбрать станцию по спектру (обзор Fs до 5 МГц) → «Настроиться». Для
прослушивания Fs = 2.4 МГц, «Слышимая полоса» ≥180 кГц. Звук идёт в Windows через
WSLg/PulseAudio. У станций с RDS слева появятся **имя станции (PS)** и
**радиотекст (RT)**.

> FM-вещание 88–108 МГц ниже штатного диапазона Pluto (325 МГц) — нужна прошивка
> с разблокированным диапазоном 70 МГц–6 ГГц.

### Анализатор спектра

```bash
./build/spectrum            # настройки SDR + спектр (для проверки приёма)
```

### Офлайн-декодер RDS

```bash
./build/rds_decode fm_capture.iq   # декод записи (кнопка «Записать IQ» в приложении fm)
./build/rds_decode selftest        # самопроверка декодера на синтетике
```

### Джаммер

```bash
./build/jammer
```
Генератор помех. В окне: форма (шум/тон/свип/много тонов), центр, полоса (Fs до
10 МГц), усиление TX, амплитуда; спектр генерируемого сигнала и диагностика TX.
Передача стартует после галочки-подтверждения и кнопки «СТАРТ». Рекомендуется
работать в эквивалент нагрузки (dummy load) или на низкой мощности.

## Подключение Pluto к WSL

- **По IP** (проще): Pluto как сетевой гаджет — uri `ip:192.168.2.1`.
- **По USB**: в Windows-PowerShell (админ) через usbipd: `usbipd list`,
  `usbipd bind --busid X-Y`, `usbipd attach --wsl --busid X-Y`. Проверка в WSL:
  `SoapySDRUtil --find`.

## Тесты

```bash
# LoRa (round-trip, чанки, шум, CFO, гейт, дележ потока):
g++ -std=c++17 -O2 -I include -I lib tests/lora_test.cpp lib/lora/lora.cpp lib/dsp/fft.cpp -o /tmp/lora_test && /tmp/lora_test
# Потоковый RDS на записи:
g++ -std=c++17 -O2 -I include -I lib tests/rds_lib_test.cpp lib/rds/rds.cpp -o /tmp/rlt && /tmp/rlt fm_capture.iq
```

## Статус

- [x] Каркас: RuntimeConfig+INI, GUI, интерфейсы `IPhy`/`ISampleIO`
- [x] OFDM (порт в `lib/`, `OfdmPhy`, фреймер длина+CRC32)
- [x] MAC+ARQ (selective-repeat, фрагментация), шифр XOR/AES-128-CTR
- [x] Транспорты: loopback, UDP, Pluto (SoapySDR, RX-only режим)
- [x] LoRa CSS (`lib/lora`, `LoraPhy`, явный заголовок+CRC, верификация sync word)
- [x] FM-радио со звуком + **RDS** (PS/RT/PI), офлайн-декодер `rds_decode`
- [x] Джаммер (шум/тон/свип/много тонов; непрерывный TX, с подтверждением передачи)
- [x] SC-OFDM (DFT-spread / SC-FDMA, низкий PAPR; round-trip BER=0, PAPR ≈ на 9 дБ ниже OFDM)
- [ ] MIMO 2×2
- [ ] FEC (свёрточный код + Витерби)
