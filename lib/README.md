# lib/ — DSP-модули

Сюда переносятся и рефакторятся под `RuntimeConfig` DSP-модули:

- из `OFDM_transceiver`: QAM, OFDM (mod/demod, PSS/SSS, пилоты), Segmenter, sequence,
  freq_offset — этап 2;
- из `sdrLessons` (переписать под `RuntimeConfig`): srrc/pulse_shaping, costas_loop,
  clock_recovery (Mueller&Muller / Gardner TED), correlate — для SC-OFDM и LoRa,
  этапы 5–6.

Пока пусто (этап 1 использует только `NullPhy`).
