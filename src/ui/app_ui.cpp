#include "ui/app_ui.h"

#include "core/app_context.h"
#include "radio/radio_controller.h"

#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_opengl3.h"
#ifdef SDR_HAVE_IMPLOT
#include "implot.h"
#endif

#include <SDL.h>
#include <SDL_opengl.h>

#include <algorithm>
#include <cstdio>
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
            if (ImGui::Selectable(items[i], selected)) {
                *current = i;
                changed = true;
            }
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    return changed;
}

// Возвращает false, если пользователь закрыл окно чата.
bool drawChatWindow(AppContext* ctx, std::vector<ChatMessage>& log) {
    // Забираем все новые входящие сообщения.
    while (auto msg = ctx->rx_messages.tryPop()) {
        log.push_back(*msg);
        if (log.size() > 1000) log.erase(log.begin(), log.begin() + (log.size() - 1000));
    }

    bool open = true;
    ImGui::SetNextWindowSize(ImVec2(460, 520), ImGuiCond_FirstUseEver);
    ImGui::Begin("Чат", &open);

    const float footer = ImGui::GetFrameHeightWithSpacing() + 4.0f;
    ImGui::BeginChild("scroll", ImVec2(0, -footer), true,
                      ImGuiWindowFlags_HorizontalScrollbar);
    for (const auto& m : log) {
        ImVec4 color;
        const char* tag;
        switch (m.origin) {
            case ChatMessage::Origin::Local:  color = ImVec4(0.55f, 0.80f, 1.0f, 1.0f); tag = "вы"; break;
            case ChatMessage::Origin::Remote: color = ImVec4(0.70f, 1.0f, 0.70f, 1.0f); tag = m.author.c_str(); break;
            default:                          color = ImVec4(0.70f, 0.70f, 0.70f, 1.0f); tag = "*"; break;
        }
        ImGui::TextColored(color, "[%s]", tag);
        ImGui::SameLine();
        ImGui::TextWrapped("%s", m.text.c_str());
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f)
        ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();

    static char input[1024] = {0};
    bool send = false;
    ImGui::PushItemWidth(-80);
    if (ImGui::InputText("##input", input, sizeof(input),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
        send = true;
    }
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (ImGui::Button("Отправить")) send = true;

    if (send && input[0] != '\0') {
        ChatMessage m;
        m.origin = ChatMessage::Origin::Local;
        {
            std::lock_guard<std::mutex> lock(ctx->config_mutex);
            m.author = ctx->config.chat.nickname;
        }
        m.text = input;
        log.push_back(m);              // показываем сразу локально
        ctx->tx_messages.push(m);      // и отправляем в радио
        input[0] = '\0';
    }

    ImGui::End();
    return open;
}

void drawSettingsWindow(AppContext* ctx, RadioController* radio, bool* show_chat) {
    ImGui::SetNextWindowSize(ImVec2(460, 640), ImGuiCond_FirstUseEver);
    ImGui::Begin("Настройки");

    std::lock_guard<std::mutex> lock(ctx->config_mutex);
    RuntimeConfig& c = ctx->config;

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

    if (ImGui::CollapsingHeader("RF", ImGuiTreeNodeFlags_DefaultOpen)) {
        double mhz_tx = c.rf.tx_freq_hz / 1e6, mhz_rx = c.rf.rx_freq_hz / 1e6;
        double sr = c.rf.sample_rate_hz / 1e6, bw = c.rf.bandwidth_hz / 1e6;
        if (ImGui::InputDouble("TX freq, МГц", &mhz_tx)) c.rf.tx_freq_hz = mhz_tx * 1e6;
        if (ImGui::InputDouble("RX freq, МГц", &mhz_rx)) c.rf.rx_freq_hz = mhz_rx * 1e6;
        if (ImGui::InputDouble("Sample rate, МГц", &sr)) c.rf.sample_rate_hz = sr * 1e6;
        if (ImGui::InputDouble("Полоса, МГц", &bw)) c.rf.bandwidth_hz = bw * 1e6;
        ImGui::InputDouble("TX gain, дБ", &c.rf.tx_gain_db);
        ImGui::InputDouble("RX gain, дБ", &c.rf.rx_gain_db);
    }

    // OFDM: пользователь задаёт только N_FFT, тип CP и Cell ID; остальное —
    // производные (показываются read-only). Модуляция тоже здесь (нужна только
    // для OFDM/SC-OFDM).
    if (ImGui::CollapsingHeader("OFDM", ImGuiTreeNodeFlags_DefaultOpen)) {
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
        if (ImGui::InputInt("Cell ID (0..503)", &c.ofdm.cell_id)) {
            c.ofdm.cell_id = std::max(0, std::min(503, c.ofdm.cell_id));
        }
        int mod = static_cast<int>(c.mod);
        if (enumCombo("Модуляция", &mod, mods, 4)) c.mod = static_cast<ModType>(mod);

        ImGui::Separator();
        ImGui::TextDisabled("Производные (LTE-нумерология):");
        ImGui::Text("Используемые поднесущие: %d", c.ofdm.n_used);
        ImGui::Text("Защитные: %d   |   Пилоты: %d", c.ofdm.n_guard, c.ofdm.n_pilots);
        ImGui::Text("Ресурсных блоков: %d   |   Символов/слот: %d", c.ofdm.n_rb, c.ofdm.syms_per_slot);
    }

    if (ImGui::CollapsingHeader("LoRa")) {
        ImGui::InputInt("SF", &c.lora.sf);
        double bw = c.lora.bw_hz / 1e3;
        if (ImGui::InputDouble("BW, кГц", &bw)) c.lora.bw_hz = bw * 1e3;
        ImGui::InputInt("CR (1..4)", &c.lora.cr);
        ImGui::Checkbox("Совместимость с Semtech", &c.lora.semtech_compatible);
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

    // --- Действия: запуск/перезапуск/остановка радио + окно чата -----------
    ImGui::Separator();
    if (!radio->active()) {
        if (ImGui::Button("Открыть чат", ImVec2(-1, 0))) {
            radio->start();    // снимок текущего конфига применяется при старте
            *show_chat = true;
        }
        ImGui::TextDisabled("Настройте параметры и откройте чат.");
    } else {
        if (ImGui::Button("Применить (перезапуск радио)", ImVec2(-1, 0))) {
            radio->start();    // start() сам останавливает старый поток
        }
        if (ImGui::Button("Остановить", ImVec2(-1, 0))) {
            radio->stop();
            *show_chat = false;
        }
        ImGui::TextDisabled("Изменения применяются по «Применить».");
    }

    ImGui::End();
}

void drawStatusWindow(AppContext* ctx) {
    ImGui::Begin("Статус и спектр");

    ImGui::Text("Линк: %s", ctx->stats.link_up.load() ? "активен" : "выключен");
    ImGui::Text("Кадров TX: %llu", (unsigned long long)ctx->stats.frames_tx.load());
    ImGui::Text("Кадров RX: %llu", (unsigned long long)ctx->stats.frames_rx.load());
    ImGui::Text("Скорость RX: %.1f бит/с", ctx->stats.rx_throughput_bps.load());
    ImGui::Text("SNR (OFDM): %.1f дБ", ctx->stats.snr_db.load());

    ImGui::Separator();
    ImGui::TextDisabled("Спектрограмма и водопад — этап 3 (ImPlot).");

    ImGui::End();
}

} // namespace

void runGui(AppContext* ctx, RadioController* radio) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init error: %s\n", SDL_GetError());
        ctx->running = false;
        return;
    }

    const char* glsl_version = "#version 130";
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    SDL_WindowFlags flags = (SDL_WindowFlags)(SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                                              SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_Window* window = SDL_CreateWindow("SDR Transceiver",
                                          SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                          1280, 800, flags);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow error: %s\n", SDL_GetError());
        SDL_Quit();
        ctx->running = false;
        return;
    }

    SDL_GLContext gl_context = SDL_GL_CreateContext(window);
    SDL_GL_MakeCurrent(window, gl_context);
    SDL_GL_SetSwapInterval(1); // vsync

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
#ifdef SDR_HAVE_IMPLOT
    ImPlot::CreateContext();
#endif
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::StyleColorsDark();

    // Встроенный шрифт ImGui содержит только латиницу — для кириллицы грузим TTF
    // с нужными глифами (диапазоны: латиница + кириллица).
    {
        static const char* kFontCandidates[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
        };
        const ImWchar* ranges = io.Fonts->GetGlyphRangesCyrillic();
        for (const char* path : kFontCandidates) {
            if (io.Fonts->AddFontFromFileTTF(path, 17.0f, nullptr, ranges) != nullptr)
                break; // первый успешно загруженный
        }
    }

    ImGui_ImplSDL2_InitForOpenGL(window, gl_context);
    ImGui_ImplOpenGL3_Init(glsl_version);

    std::vector<ChatMessage> chat_log;
    bool show_chat = false;

    while (ctx->running.load()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT)
                ctx->running = false;
            if (event.type == SDL_WINDOWEVENT &&
                event.window.event == SDL_WINDOWEVENT_CLOSE &&
                event.window.windowID == SDL_GetWindowID(window))
                ctx->running = false;
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());

        drawSettingsWindow(ctx, radio, &show_chat);
        drawStatusWindow(ctx);
        // Окно чата открывается только после нажатия «Открыть чат».
        if (show_chat) {
            if (!drawChatWindow(ctx, chat_log)) {  // пользователь закрыл окно
                show_chat = false;
                radio->stop();
            }
        }

        ImGui::Render();
        glViewport(0, 0, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
        glClearColor(0.08f, 0.09f, 0.10f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
#ifdef SDR_HAVE_IMPLOT
    ImPlot::DestroyContext();
#endif
    ImGui::DestroyContext();

    SDL_GL_DeleteContext(gl_context);
    SDL_DestroyWindow(window);
    SDL_Quit();

    ctx->running = false;
}

} // namespace sdr
