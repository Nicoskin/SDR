# lib/ — DSP-модули

Сюда переносятся и рефакторятся под `RuntimeConfig` DSP-модули:

- из `OFDM_transceiver`: QAM, OFDM (mod/demod, PSS/SSS, пилоты), Segmenter, sequence,
  freq_offset — этап 2;
- из `sdrLessons` (переписать под `RuntimeConfig`): srrc/pulse_shaping, costas_loop,
  clock_recovery (Mueller&Muller / Gardner TED), correlate — для SC-OFDM и LoRa,
  этапы 5–6.

## Сделано (этап 2)
- `dsp/fft` — БПФ/ОБПФ/fftshift.
- `qam/` — BPSK/QPSK/QAM16/QAM64 (mod/demod), карты созвездий.
- `ofdm/` — `OfdmParams` (замена config.h), `sequence` (PSS Zadoff-Chu, SSS, пилоты),
  `ofdm_mod`/`ofdm_demod` (PSS-таймсинк, CP-корреляция, оценка канала по пилотам),
  `freq_offset` (CFO по PSS).
- `framing/slot_framer` — чистое кадрирование под слот (длина+CRC32+LFSR-скремблер),
  ЗАМЕНА оригинального `Segmenter` (у того рассинхрон смещений полей и переполнение
  при заполнении слота — round-trip ненадёжен).

Все макросы `config.h` (N_FFT/G_SUBCAR/N_PILOTS/CP_LEN/...) заменены на поля
`OfdmParams`, прокинутые из `RuntimeConfig`. Алгоритмы сохранены 1:1.
