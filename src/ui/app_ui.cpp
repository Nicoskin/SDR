#include "ui/app_ui.h"

#include "core/app_context.h"
#include "radio/radio_controller.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#ifdef SDR_HAVE_IMPLOT
#include "implot.h"
#endif

#include <SDL.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace sdr {

namespace {

// Универсальный combo для enum, заданного массивом подписей.
bool enumCombo(const char* label, int* current, const char* const* items, int count) {
    bool changed = false;
    if (ImGui::BeginCombo(label, items[*current])) {
        for (int i = 0; i < count; ++i) {
            bool selected = (*current == i);
            if (ImGui::Selectable(items[i], selected)) { *current = i; changed = true; }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

std::string baseName(const std::string& path) {
    auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Нормализует путь: Windows-вид (C:\Users\..) -> WSL (/mnt/c/Users/..).
std::string normalizePath(std::string p) {
    if (p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':') {
        char drive = static_cast<char>(std::tolower(static_cast<unsigned char>(p[0])));
        std::string rest = p.substr(2);
        for (auto& ch : rest) if (ch == '\\') ch = '/';
        return std::string("/mnt/") + drive + rest;
    }
    return p;
}

// Встроенный браузер файлов (модалка). Навигация по std::filesystem; выбор
// файла кладёт его полный путь в selected и закрывает попап.
void drawFileBrowser(std::filesystem::path& cwd, std::string& selected) {
    ImGui::SetNextWindowSize(ImVec2(560, 420), ImGuiCond_FirstUseEver);
    if (!ImGui::BeginPopupModal("Выбор файла", nullptr)) return;

    // Редактируемая строка пути — можно вставить из буфера обмена (Ctrl+V).
    static std::string shown;
    static char pathbuf[1024];
    if (shown != cwd.string()) {
        shown = cwd.string();
        std::snprintf(pathbuf, sizeof(pathbuf), "%s", shown.c_str());
    }
    ImGui::PushItemWidth(-90);
    bool go = ImGui::InputText("##path", pathbuf, sizeof(pathbuf), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::Button("Перейти")) go = true;
    if (go) {
        std::error_code ec;
        std::filesystem::path p(normalizePath(pathbuf));
        if (std::filesystem::is_directory(p, ec)) {
            cwd = p;
        } else if (std::filesystem::is_regular_file(p, ec)) {
            selected = p.string();
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::Separator();
    ImGui::BeginChild("flist", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() - 4), true);

    if (cwd.has_parent_path() && ImGui::Selectable("[ .. ]")) cwd = cwd.parent_path();

    std::vector<std::filesystem::path> dirs, files;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(cwd, ec), end; it != end; it.increment(ec)) {
        std::error_code ec2;
        if (it->is_directory(ec2)) dirs.push_back(it->path());
        else                       files.push_back(it->path());
    }
    auto byName = [](const std::filesystem::path& a, const std::filesystem::path& b) {
        return a.filename().string() < b.filename().string();
    };
    std::sort(dirs.begin(), dirs.end(), byName);
    std::sort(files.begin(), files.end(), byName);

    for (auto& d : dirs) {
        std::string label = "[ " + d.filename().string() + " ]";
        if (ImGui::Selectable(label.c_str())) cwd = d;
    }
    for (auto& f : files) {
        if (ImGui::Selectable(f.filename().string().c_str())) {
            selected = f.string();
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndChild();

    if (ImGui::Button("Отмена")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

// --------------------------- Окно чата -------------------------------------

bool drawChatWindow(AppContext* ctx, std::vector<ChatMessage>& log) {
    // Забираем входящие сообщения и квитанции доставки.
    while (auto msg = ctx->rx_messages.tryPop()) {
        if (msg->ack_notice) {
            for (auto it = log.rbegin(); it != log.rend(); ++it) {
                if (it->origin == ChatMessage::Origin::Local && it->client_id == msg->client_id) {
                    it->acked = !msg->failed;
                    it->failed = msg->failed;
                    break;
                }
            }
            continue;
        }
        log.push_back(*msg);
        if (log.size() > 1000) log.erase(log.begin(), log.begin() + (log.size() - 1000));
    }

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.62f, vp->WorkPos.y + 20),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.34f, vp->WorkSize.y * 0.6f),
                            ImGuiCond_FirstUseEver);
    bool open = true;
    ImGui::Begin("Чат", &open);

    // Скорость: только максимальная (обнуляется при перезапуске радио).
    ImGui::Text("макс. скорость: %.0f бит/с", ctx->stats.rx_max_bps.load());
    ImGui::SameLine();
    if (ImGui::SmallButton("Копировать всё")) {
        std::string all;
        for (const auto& m : log) {
            const char* who = m.origin == ChatMessage::Origin::Local ? "вы"
                            : m.origin == ChatMessage::Origin::Remote ? m.author.c_str() : "*";
            all += "[" + std::string(who) + "] " + m.text + "\n";
        }
        ImGui::SetClipboardText(all.c_str());
    }
    ImGui::Separator();

    const ImGuiStyle& st = ImGui::GetStyle();
    const float footer = ImGui::GetFrameHeightWithSpacing()
                       + ImGui::GetTextLineHeight() * 3.0f + st.FramePadding.y * 2.0f
                       + st.ItemSpacing.y * 2.0f + 8.0f;
    ImGui::BeginChild("scroll", ImVec2(0, -footer), true); // без гориз. скролла -> перенос
    for (int i = 0; i < static_cast<int>(log.size()); ++i) {
        const auto& m = log[i];
        ImVec4 color;
        const char* tag;
        switch (m.origin) {
            case ChatMessage::Origin::Local:  color = ImVec4(0.55f, 0.80f, 1.0f, 1.0f); tag = "вы"; break;
            case ChatMessage::Origin::Remote: color = ImVec4(0.70f, 1.0f, 0.70f, 1.0f); tag = m.author.c_str(); break;
            default:                          color = ImVec4(0.70f, 0.70f, 0.70f, 1.0f); tag = "*"; break;
        }
        ImGui::PushID(i);
        ImGui::BeginGroup();
        ImGui::TextColored(color, "[%s]", tag);
        ImGui::SameLine();
        ImGui::TextWrapped("%s", m.text.c_str());
        if (m.origin == ChatMessage::Origin::Local) {
            ImGui::SameLine();
            if (m.failed)     ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), " (не доставлено)");
            else if (m.acked) ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), " \xE2\x9C\x93");
            else              ImGui::TextDisabled(" ...");
        }
        ImGui::EndGroup();
        if (ImGui::BeginPopupContextItem("mctx")) {
            if (ImGui::MenuItem("Копировать")) {
                std::string t = "[" + std::string(tag) + "] " + m.text;
                ImGui::SetClipboardText(t.c_str());
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();

    static uint32_t next_client_id = 1;
    auto nickname = [&]() {
        std::lock_guard<std::mutex> lock(ctx->config_mutex);
        return ctx->config.chat.nickname;
    };

    const float btnW = ImGui::CalcTextSize("Отправить").x + ImGui::GetStyle().FramePadding.x * 2.0f + 10.0f;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;

    static char input[2048] = {0};
    static bool focus_input = false;
    static std::string selected_file;
    static std::filesystem::path fb_cwd;

    // --- панель: эмодзи + выбор файла + чип выбранного файла ---
    if (ImGui::Button("Эмодзи")) ImGui::OpenPopup("emoji_popup");
    ImGui::SameLine();
    if (ImGui::Button("Файл")) {
        if (fb_cwd.empty()) {
            const char* home = std::getenv("HOME");
            fb_cwd = home ? std::filesystem::path(home) : std::filesystem::current_path();
        }
        ImGui::OpenPopup("Выбор файла");
    }
    if (!selected_file.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", baseName(selected_file).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("x##clearfile")) selected_file.clear();
    }

    if (ImGui::BeginPopup("emoji_popup")) {
        static const char* kEmojis[] = {
            ":)", ":D", ";)", ":(", ":P", ":O",
            "8)", ":|", ":*", "xD", "B)", ":'(",
            "\xE2\x99\xA5", "\xE2\x98\xBA", "\xE2\x98\xB9", "\xE2\x98\x85",
            "\xE2\x9C\x93", "\xE2\x9C\x97", "\xE2\x86\x92", "\xE2\x99\xAA"
        };
        const int perRow = 6;
        const int count = static_cast<int>(sizeof(kEmojis) / sizeof(kEmojis[0]));
        for (int i = 0; i < count; ++i) {
            if (ImGui::Button(kEmojis[i], ImVec2(40, 0))) {
                size_t len = std::strlen(input);
                std::snprintf(input + len, sizeof(input) - len, "%s", kEmojis[i]);
            }
            if ((i + 1) % perRow != 0 && i + 1 < count) ImGui::SameLine();
        }
        ImGui::EndPopup();
    }

    drawFileBrowser(fb_cwd, selected_file);

    // --- многострочный ввод (перенос строк) + Отправить ---
    // Enter — отправка, Ctrl+Enter — перенос строки.
    if (focus_input) { ImGui::SetKeyboardFocusHere(); focus_input = false; }
    ImVec2 inSize(-(btnW + spacing), ImGui::GetTextLineHeight() * 3.0f + st.FramePadding.y * 2.0f);
    bool enter = ImGui::InputTextMultiline("##input", input, sizeof(input), inSize,
                                           ImGuiInputTextFlags_EnterReturnsTrue |
                                           ImGuiInputTextFlags_CtrlEnterForNewLine |
                                           ImGuiInputTextFlags_WordWrap);
    ImGui::SameLine();
    bool clickSend = ImGui::Button("Отправить", ImVec2(btnW, 0));

    if (enter || clickSend) {
        bool sent = false;
        if (input[0] != '\0') {
            ChatMessage m;
            m.origin = ChatMessage::Origin::Local;
            m.author = nickname();
            m.text = input;
            m.client_id = next_client_id++;
            log.push_back(m);
            ctx->tx_messages.push(m);
            input[0] = '\0';
            sent = true;
        }
        if (!selected_file.empty()) {
            std::ifstream f(selected_file, std::ios::binary);
            ChatMessage sys;
            sys.origin = ChatMessage::Origin::System;
            sys.author = "system";
            if (!f) {
                sys.text = "не удалось открыть файл: " + selected_file;
                log.push_back(sys);
            } else {
                std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)),
                                          std::istreambuf_iterator<char>());
                if (data.size() > 8192) {
                    sys.text = "файл больше 8 КБ — не отправлен (демо-ограничение транспорта)";
                    log.push_back(sys);
                } else {
                    std::string base = baseName(selected_file);
                    ChatMessage m;
                    m.origin = ChatMessage::Origin::Local;
                    m.author = nickname();
                    m.is_file = true;
                    m.filename = base;
                    m.file_data = data;
                    m.client_id = next_client_id++;
                    m.text = "файл: " + base + " (" + std::to_string(data.size()) + " байт)";
                    log.push_back(m);
                    ctx->tx_messages.push(m);
                }
            }
            selected_file.clear();
            sent = true;
        }
        if (sent) focus_input = true; // курсор остаётся в поле ввода
    }

    ImGui::End();
    return open;
}

// --------------------------- Окно настроек ---------------------------------

void drawSettingsWindow(AppContext* ctx, RadioController* radio, bool* show_chat) {
    ImGui::Begin("Настройки");

    std::lock_guard<std::mutex> lock(ctx->config_mutex);
    RuntimeConfig& c = ctx->config;

    ImGui::PushItemWidth(130.0f); // узкие поля ввода, чтобы подписи помещались

    static const char* roles[]      = {"tx", "rx", "duplex"};
    static const char* phys[]       = {"null", "ofdm", "sc-ofdm", "lora"};
    static const char* transports[] = {"loopback", "udp", "pluto"};
    static const char* mods[]       = {"bpsk", "qpsk", "qam16", "qam64"};
    static const char* cryptos[]    = {"none", "xor", "aes"};
    static const char* fftItems[]   = {"128", "256", "512", "1024"};
    static const char* cpItems[]    = {"обычный", "расширенный"};

    int role = static_cast<int>(c.role);
    if (enumCombo("Роль", &role, roles, 3)) c.role = static_cast<Role>(role);
    int phy = static_cast<int>(c.phy);
    if (enumCombo("PHY", &phy, phys, 4)) c.phy = static_cast<PhyType>(phy);
    int tr = static_cast<int>(c.transport);
    if (enumCombo("Транспорт", &tr, transports, 3)) c.transport = static_cast<TransportType>(tr);

    // Все блоки свёрнуты, кроме «Чат».
    if (ImGui::CollapsingHeader("RF")) {
        // Частоты в МГц, частота дискретизации и полоса — в кГц.
        double mhz_tx = c.rf.tx_freq_hz / 1e6, mhz_rx = c.rf.rx_freq_hz / 1e6;
        double srk = c.rf.sample_rate_hz / 1e3, bwk = c.rf.bandwidth_hz / 1e3;
        if (ImGui::InputDouble("TX freq, МГц", &mhz_tx, 1.0, 10.0, "%.9g")) c.rf.tx_freq_hz = mhz_tx * 1e6;
        if (ImGui::InputDouble("RX freq, МГц", &mhz_rx, 1.0, 10.0, "%.9g")) c.rf.rx_freq_hz = mhz_rx * 1e6;
        if (ImGui::InputDouble("Sample rate, кГц", &srk, 10.0, 100.0, "%.9g")) c.rf.sample_rate_hz = srk * 1e3;
        if (ImGui::InputDouble("Полоса, кГц", &bwk, 10.0, 100.0, "%.9g")) c.rf.bandwidth_hz = bwk * 1e3;
        // Усиления ограничены диапазонами AD9361/Pluto: RX 0..73 дБ, TX −89..0 дБ.
        if (ImGui::InputDouble("RX gain, дБ (0..73)", &c.rf.rx_gain_db, 1.0, 5.0, "%g"))
            c.rf.rx_gain_db = std::clamp(c.rf.rx_gain_db, 0.0, 73.0);
        if (ImGui::InputDouble("TX gain, дБ (−89..0)", &c.rf.tx_gain_db, 1.0, 5.0, "%g"))
            c.rf.tx_gain_db = std::clamp(c.rf.tx_gain_db, -89.0, 0.0);
        // Внутренний loopback Pluto — для теста на одном устройстве без кабеля.
        static const char* lbItems[] = {"выкл", "цифровой TX→RX", "RF (аналог)"};
        int lb = (c.rf.pluto_loopback >= 0 && c.rf.pluto_loopback <= 2) ? c.rf.pluto_loopback : 0;
        if (enumCombo("Внутр. loopback (Pluto)", &lb, lbItems, 3)) c.rf.pluto_loopback = lb;

        // Подбор Fs/полосы под текущий режим.
        if (ImGui::Button("Подстроить под передачу")) {
            if (c.phy == PhyType::Lora) {
                // Pluto не умеет Fs ниже ~520 кГц, поэтому для узкого LoRa-сигнала
                // оверсэмплим до ближайшей степени двойки от BW, но не ниже ~1 МГц.
                double sr = c.lora.bw_hz;
                while (sr < 1.0e6) sr *= 2.0; // 125к->1М, 250к->1М, 500к->1М, 1М->1М
                c.rf.sample_rate_hz = sr;
                c.rf.bandwidth_hz = c.lora.bw_hz; // аналоговый фильтр = полоса LoRa
            } else {
                switch (c.ofdm.n_fft) { // LTE-нумерология: Fs = N_FFT * 15 кГц
                    case 128:  c.rf.sample_rate_hz = 1.92e6;  c.rf.bandwidth_hz = 1.4e6; break;
                    case 256:  c.rf.sample_rate_hz = 3.84e6;  c.rf.bandwidth_hz = 3.0e6; break;
                    case 512:  c.rf.sample_rate_hz = 7.68e6;  c.rf.bandwidth_hz = 5.0e6; break;
                    case 1024: c.rf.sample_rate_hz = 15.36e6; c.rf.bandwidth_hz = 10.0e6; break;
                    default:   c.rf.sample_rate_hz = c.ofdm.n_fft * 15000.0;
                               c.rf.bandwidth_hz = c.rf.sample_rate_hz * 0.75; break;
                }
            }
        }
        ImGui::TextDisabled("loopback/Fs/полоса применяются при запуске/«Применить»");
    }

    if (ImGui::CollapsingHeader("OFDM")) {
        int fftIdx = 0;
        for (int i = 0; i < 4; ++i) if (c.ofdm.n_fft == kOfdmFftSizes[i]) { fftIdx = i; break; }
        if (enumCombo("Поднесущих (N_FFT)", &fftIdx, fftItems, 4)) {
            c.ofdm.n_fft = kOfdmFftSizes[fftIdx];
            applyOfdmDerived(c.ofdm);
        }
        int cpIdx = c.ofdm.cp_len ? 1 : 0;
        if (enumCombo("Циклический префикс", &cpIdx, cpItems, 2)) {
            c.ofdm.cp_len = cpIdx;
            applyOfdmDerived(c.ofdm);
        }
        if (ImGui::InputInt("Cell ID (0..503)", &c.ofdm.cell_id))
            c.ofdm.cell_id = std::max(0, std::min(503, c.ofdm.cell_id));
        int mod = static_cast<int>(c.mod);
        if (enumCombo("Модуляция", &mod, mods, 4)) c.mod = static_cast<ModType>(mod);

        ImGui::Separator();
        ImGui::TextDisabled("Производные (LTE-нумерология):");
        ImGui::Text("Используемые поднесущие: %d", c.ofdm.n_used);
        ImGui::Text("Защитные: %d   |   Пилоты: %d", c.ofdm.n_guard, c.ofdm.n_pilots);
        ImGui::Text("Ресурсных блоков: %d   |   Символов/слот: %d", c.ofdm.n_rb, c.ofdm.syms_per_slot);
    }

    if (ImGui::CollapsingHeader("LoRa")) {
        if (ImGui::InputInt("SF (5..15)", &c.lora.sf))
            c.lora.sf = std::clamp(c.lora.sf, 5, 15);
        double bw = c.lora.bw_hz / 1e3;
        if (ImGui::InputDouble("BW, кГц", &bw, 1.0, 25.0, "%.0f")) c.lora.bw_hz = bw * 1e3;
        if (ImGui::InputInt("CR (1..4)", &c.lora.cr))
            c.lora.cr = std::clamp(c.lora.cr, 1, 4);
        ImGui::Checkbox("Совместимость с Semtech", &c.lora.semtech_compatible);
    }

    if (ImGui::CollapsingHeader("UDP (диалог двух экземпляров)")) {
        static char host[64];
        std::snprintf(host, sizeof(host), "%s", c.udp.peer_host.c_str());
        if (ImGui::InputText("Хост пира", host, sizeof(host))) c.udp.peer_host = host;
        ImGui::InputInt("Порт приёма (rx)", &c.udp.rx_port);
        ImGui::InputInt("Порт передачи (tx)", &c.udp.tx_port);
        if (ImGui::Button("Поменять порты местами")) std::swap(c.udp.rx_port, c.udp.tx_port);
        ImGui::TextDisabled("2-й экземпляр: поменяйте rx/tx местами.");
    }

    if (ImGui::CollapsingHeader("Шифрование")) {
        int cr = static_cast<int>(c.crypto.type);
        if (enumCombo("Тип", &cr, cryptos, 3)) c.crypto.type = static_cast<CryptoType>(cr);
        static char key[256];
        std::snprintf(key, sizeof(key), "%s", c.crypto.key.c_str());
        if (ImGui::InputText("Ключ", key, sizeof(key))) c.crypto.key = key;
    }

    if (ImGui::CollapsingHeader("Чат", ImGuiTreeNodeFlags_DefaultOpen)) {
        static char nick[128];
        std::snprintf(nick, sizeof(nick), "%s", c.chat.nickname.c_str());
        if (ImGui::InputText("Ник", nick, sizeof(nick))) c.chat.nickname = nick;
        ImGui::Checkbox("ARQ (надёжная доставка)", &c.chat.arq);
    }

    ImGui::Separator();
    auto pushBtnColor = [](ImVec4 c) {
        ImGui::PushStyleColor(ImGuiCol_Button, c);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(c.x * 1.2f, c.y * 1.2f, c.z * 1.2f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(c.x * 0.8f, c.y * 0.8f, c.z * 0.8f, 1.0f));
    };
    if (!radio->active()) {
        pushBtnColor(ImVec4(0.20f, 0.55f, 0.22f, 1.0f)); // зелёная
        if (ImGui::Button("Открыть чат", ImVec2(-1, 0))) {
            radio->start();
            *show_chat = true;
        }
        ImGui::PopStyleColor(3);
        ImGui::TextDisabled("Настройте параметры и откройте чат.");
    } else {
        pushBtnColor(ImVec4(0.20f, 0.55f, 0.22f, 1.0f)); // «Применить» — зелёная
        if (ImGui::Button("Применить (перезапуск радио)", ImVec2(-1, 0))) radio->start();
        ImGui::PopStyleColor(3);
        pushBtnColor(ImVec4(0.65f, 0.18f, 0.18f, 1.0f)); // «Остановить» — красная
        if (ImGui::Button("Остановить", ImVec2(-1, 0))) {
            radio->stop();
            *show_chat = false;
        }
        ImGui::PopStyleColor(3);
        ImGui::TextDisabled("Изменения применяются по «Применить».");
    }

    ImGui::PopItemWidth();
    ImGui::End();
}

// --------------------------- Окно статуса ----------------------------------

void drawStatusWindow(AppContext* ctx) {
    ImGui::Begin("Статус");

    ImGui::Text("Линк: %s", ctx->stats.link_up.load() ? "активен" : "выключен");

    // --- проверка работы SDR/потока приёма ---
    bool streaming = ctx->stats.rx_streaming.load();
    double sps = ctx->stats.rx_sps.load();
    double lvl = ctx->stats.rx_level_db.load();
    if (!ctx->stats.link_up.load()) {
        ImGui::TextDisabled("SDR: радио не запущено");
    } else if (streaming) {
        ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.5f, 1.0f), "SDR: поток активен");
        ImGui::Text("  RX: %.2f Мотсч/с, уровень", sps / 1e6);
        ImGui::SameLine();
        // Цвет уровня: -90 дБFS (красный, плохо) -> -30 дБFS (зелёный, хорошо).
        float t = std::clamp(static_cast<float>((lvl + 90.0) / 60.0), 0.0f, 1.0f);
        ImVec4 col(1.0f - t, 0.30f + 0.70f * t, 0.25f, 1.0f);
        ImGui::TextColored(col, "%.1f дБFS", lvl);
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "SDR: нет данных от устройства");
    }

    ImGui::Separator();
    ImGui::Text("Кадров TX: %llu  |  RX: %llu",
                (unsigned long long)ctx->stats.frames_tx.load(),
                (unsigned long long)ctx->stats.frames_rx.load());
    ImGui::Text("SNR (OFDM): %.1f дБ", ctx->stats.snr_db.load());

    ImGui::Separator();
    ImGui::TextDisabled("ARQ:");
    ImGui::Text("ACK: %llu  |  ретрансмиты: %llu",
                (unsigned long long)ctx->stats.acks.load(),
                (unsigned long long)ctx->stats.retransmits.load());
    ImGui::Text("потеряно: %llu  |  ждут ACK: %llu",
                (unsigned long long)ctx->stats.dropped.load(),
                (unsigned long long)ctx->stats.unacked.load());

    ImGui::End();
}

// --------------------------- Окно спектра ----------------------------------

void drawSpectrumWindow(AppContext* ctx) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.62f,
                                   vp->WorkPos.y + vp->WorkSize.y * 0.64f),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.34f, vp->WorkSize.y * 0.33f),
                            ImGuiCond_FirstUseEver);

    bool visible = ImGui::Begin("Спектр");
    if (visible) {
        static const char* fftItems[] = {"128", "256", "512", "1024"};
        static const int   fftVals[]  = {128, 256, 512, 1024};
        int idx = 1;
        int curFft = ctx->spectrum.fft_size.load();
        for (int i = 0; i < 4; ++i) if (fftVals[i] == curFft) { idx = i; break; }
        if (enumCombo("Размер FFT", &idx, fftItems, 4)) ctx->spectrum.fft_size = fftVals[idx];

        // Высота водопада и скорость прокрутки. Максимум обоих ~ SR/FFT (= одна
        // строка на каждое окно FFT — предельное временное разрешение).
        double srhz;
        { std::lock_guard<std::mutex> lk(ctx->config_mutex); srhz = ctx->config.rf.sample_rate_hz; }
        int fftN = ctx->spectrum.fft_size.load();
        int hardMax = std::clamp((int)(srhz / std::max(1, fftN)), 10, 6000);
        // Ползунок + числовой ввод (можно и тянуть, и вписать вручную).
        auto sliderInput = [](const char* label, int* v, int lo, int hi) -> bool {
            bool ch = false;
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
            std::string sid = std::string("##s") + label;
            if (ImGui::SliderInt(sid.c_str(), v, lo, hi)) ch = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(72.0f);
            if (ImGui::InputInt(label, v, 0, 0)) ch = true;
            *v = std::clamp(*v, lo, hi);
            return ch;
        };
        int rt = std::clamp(ctx->spectrum.rows_target.load(), 10, hardMax);
        if (sliderInput("Строк##rows", &rt, 10, hardMax)) ctx->spectrum.rows_target = rt;
        int rps = std::clamp(ctx->spectrum.rows_per_sec.load(), 1, hardMax);
        if (sliderInput("Скорость, стр/с##spd", &rps, 1, hardMax)) ctx->spectrum.rows_per_sec = rps;

        // Чувствительность = диапазон дБ цветовой шкалы (dBFS).
        ImGui::TextUnformatted("Чувствительность, дБ");
        float dmin = ctx->spectrum.db_min.load();
        float dmax = ctx->spectrum.db_max.load();
        ImGui::SetNextItemWidth(-1);
        if (ImGui::DragFloatRange2("##sens", &dmin, &dmax, 1.0f,
                                   -180.0f, 10.0f, "мин %.0f", "макс %.0f")) {
            ctx->spectrum.db_min = dmin;
            ctx->spectrum.db_max = dmax;
        }

        bool paused = ctx->spectrum.paused.load();
        if (ImGui::Checkbox("Пауза", &paused)) ctx->spectrum.paused = paused;
        ImGui::SameLine();
        ImGui::TextDisabled(ctx->stats.link_up.load() ? "(радио работает)" : "(радио выключено)");

#ifdef SDR_HAVE_IMPLOT
        // Реальная ось частоты: центр = несущая RX, ширина = sample_rate.
        double f0, span, bwm;
        {
            std::lock_guard<std::mutex> lock(ctx->config_mutex);
            f0   = ctx->config.rf.rx_freq_hz / 1e6;
            span = ctx->config.rf.sample_rate_hz / 1e6;
            bwm  = ctx->config.rf.bandwidth_hz / 1e6;
        }
        double xlo = f0 - span / 2, xhi = f0 + span / 2;

        std::vector<float> wf, last;
        int bins = 0, rows = 0;
        ctx->spectrum.snapshot(wf, last, bins, rows);
        ImPlot::PushColormap(ImPlotColormap_Jet); // слабые синие, сильные красные
        if (bins > 0 &&
            ImPlot::BeginPlot("##waterfall", ImVec2(-1, -1),
                              ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText)) {
            ImPlot::SetupAxes("частота, МГц", "время",
                              ImPlotAxisFlags_NoGridLines, ImPlotAxisFlags_NoDecorations);
            // Once — задаём начальный вид по частоте, но оставляем зум/панораму.
            ImPlot::SetupAxisLimits(ImAxis_X1, xlo, xhi, ImPlotCond_Once);
            ImPlot::SetupAxisLimits(ImAxis_Y1, 0, 1, ImPlotCond_Once);
            ImPlot::PlotHeatmap("##wf", wf.data(), rows, bins,
                                ctx->spectrum.db_min.load(), ctx->spectrum.db_max.load(),
                                nullptr, ImPlotPoint(xlo, 0), ImPlotPoint(xhi, 1));
            // Вертикальные линии — края полосы (несущая ± BW/2).
            double edges[2] = {f0 - bwm / 2, f0 + bwm / 2};
            ImPlot::PlotInfLines("полоса", edges, 2);
            ImPlot::EndPlot();
        } else if (bins == 0) {
            ImGui::TextDisabled("Нет данных (запустите радио и приём).");
        }
        ImPlot::PopColormap();
#else
        ImGui::TextDisabled("Спектрограмма недоступна (собрано без ImPlot).");
#endif
    }
    ImGui::End();
}

// Окно «Созвездие» — скаттер эквализованных QAM-символов (OFDM/SC-OFDM).
void drawConstellationWindow(AppContext* ctx) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.62f,
                                   vp->WorkPos.y + vp->WorkSize.y * 0.30f),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(vp->WorkSize.x * 0.24f, vp->WorkSize.y * 0.30f),
                            ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Созвездие")) {
#ifdef SDR_HAVE_IMPLOT
        // Послесвечение (фосфор): храним пачки точек с временем; новые яркие/залитые,
        // старые тускнеют — заливка гаснет квадратично, остаётся только обводка.
        static float lifetime = 2.0f;       // время жизни точки, с
        static uint64_t last_gen = 0;
        static std::deque<std::pair<double, SampleVec>> hist;

        ImGui::SetNextItemWidth(-120);
        ImGui::SliderFloat("Длительность, с", &lifetime, 0.2f, 15.0f, "%.1f");

        double now = ImGui::GetTime();
        uint64_t g = ctx->constellation.gen.load();
        if (g != last_gen) { last_gen = g; hist.emplace_back(now, ctx->constellation.get()); }
        while (!hist.empty() && (now - hist.front().first > lifetime || hist.size() > 600))
            hist.pop_front();

        size_t total = 0;
        if (ImPlot::BeginPlot("##constel", ImVec2(-1, -1), ImPlotFlags_NoLegend | ImPlotFlags_Equal)) {
            ImPlot::SetupAxes("I", "Q");
            ImPlot::SetupAxisLimits(ImAxis_X1, -1.6, 1.6, ImPlotCond_Once);
            ImPlot::SetupAxisLimits(ImAxis_Y1, -1.6, 1.6, ImPlotCond_Once);
            int bi = 0;
            for (auto& batch : hist) {
                const SampleVec& pts = batch.second;
                if (pts.empty()) { ++bi; continue; }
                float age = (float)((now - batch.first) / lifetime); // 0 новые .. 1 старые
                float life = 1.0f - std::clamp(age, 0.0f, 1.0f);
                ImVec4 fill(0.35f, 0.95f, 0.45f, life * life);             // заливка гаснет быстро
                ImVec4 outline(0.35f, 0.95f, 0.45f, 0.12f + 0.88f * life); // обводка держится дольше
                std::vector<float> xs, ys; xs.reserve(pts.size()); ys.reserve(pts.size());
                for (const auto& p : pts) { xs.push_back(p.real()); ys.push_back(p.imag()); }
                total += pts.size();
                ImPlotSpec spec;
                spec.Marker = ImPlotMarker_Circle;
                spec.MarkerSize = 2.0f;
                spec.MarkerFillColor = fill;     // залитая сердцевина (тускнеет)
                spec.MarkerLineColor = outline;  // обводка (держится дольше -> «контур»)
                char id[16]; std::snprintf(id, sizeof id, "##b%d", bi++);
                ImPlot::PlotScatter(id, xs.data(), ys.data(), (int)xs.size(), spec);
            }
            ImPlot::EndPlot();
        }
        if (total) ImGui::TextDisabled("точек: %zu, пачек: %zu (OFDM/SC-OFDM)", total, hist.size());
        else ImGui::TextDisabled("Нет данных. Нужен приём OFDM/SC-OFDM.");
#else
        ImGui::TextDisabled("Созвездие недоступно (собрано без ImPlot).");
#endif
    }
    ImGui::End();
}

// Начальная док-раскладка: слева Статус (сверху) и Настройки (снизу),
// Чат и Спектр — плавающие справа. Строится один раз, если нет imgui.ini.
void buildDefaultLayout(ImGuiID dockspace_id) {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, vp->Size);

    ImGuiID center = dockspace_id;
    ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.30f, nullptr, &center);
    ImGuiID left_bottom = left;
    ImGuiID left_top = ImGui::DockBuilderSplitNode(left, ImGuiDir_Up, 0.38f, nullptr, &left_bottom);

    ImGui::DockBuilderDockWindow("Статус", left_top);
    ImGui::DockBuilderDockWindow("Настройки", left_bottom);
    ImGui::DockBuilderFinish(dockspace_id);
}

} // namespace

void runGui(AppContext* ctx, RadioController* radio) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init error: %s\n", SDL_GetError());
        ctx->running = false;
        return;
    }

    // Окно ~на 20% больше прежнего (1280x800 -> 1536x960).
    SDL_WindowFlags flags = (SDL_WindowFlags)(SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Window* window = SDL_CreateWindow("Chat",
                                          SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          1690, 1056, flags);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow error: %s\n", SDL_GetError());
        SDL_Quit();
        ctx->running = false;
        return;
    }

    // SDL_Renderer с вертикальной синхронизацией — кадры ограничены частотой
    // монитора (≈60 fps), CPU не загружается на 100% (в отличие от GL под WSLg).
    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (!renderer)
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        std::fprintf(stderr, "SDL_CreateRenderer error: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        ctx->running = false;
        return;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
#ifdef SDR_HAVE_IMPLOT
    ImPlot::CreateContext();
#endif
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = "config/sdr_ui.ini"; // layout в папке config
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::StyleColorsDark();

    {
        static const char* kFontCandidates[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
        };
        const ImWchar* ranges = io.Fonts->GetGlyphRangesCyrillic();
        for (const char* path : kFontCandidates)
            if (io.Fonts->AddFontFromFileTTF(path, 17.0f, nullptr, ranges) != nullptr) break;
    }

    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    std::vector<ChatMessage> chat_log;
    bool show_chat = false;
    bool layout_built = std::filesystem::exists("config/sdr_ui.ini"); // не перестраивать, если есть сохранённая раскладка

    while (ctx->running.load()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) ctx->running = false;
            if (event.type == SDL_WINDOWEVENT &&
                event.window.event == SDL_WINDOWEVENT_CLOSE &&
                event.window.windowID == SDL_GetWindowID(window))
                ctx->running = false;
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        ImGuiID dockspace_id = ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
        if (!layout_built) {
            layout_built = true;
            buildDefaultLayout(dockspace_id);
        }

        drawStatusWindow(ctx);
        drawSettingsWindow(ctx, radio, &show_chat);
        drawSpectrumWindow(ctx);
        drawConstellationWindow(ctx);
        if (show_chat) {
            if (!drawChatWindow(ctx, chat_log)) {
                show_chat = false;
                radio->stop();
            }
        }

        ImGui::Render();
        SDL_RenderSetScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(renderer, 20, 23, 26, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
#ifdef SDR_HAVE_IMPLOT
    ImPlot::DestroyContext();
#endif
    ImGui::DestroyContext();

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    ctx->running = false;
}

} // namespace sdr
