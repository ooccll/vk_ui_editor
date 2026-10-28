#include "ui_widgets.h"
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>

static void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", message); std::exit(1); }
}
struct Harness {
    char text[256] = "name";
    Harness() {
        ImGui::CreateContext(); auto& io = ImGui::GetIO();
        io.IniFilename = nullptr; io.DisplaySize = ImVec2(800, 600); io.DeltaTime = .05f;
        io.ConfigInputTrickleEventQueue = false;
        unsigned char* pixels; int w, h;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    }
    ~Harness() { ImGui::DestroyContext(); }
    void key(ImGuiKey key, bool down) { ImGui::GetIO().AddKeyEvent(key, down); }
    void frame(const std::function<void()>& draw, bool ime = false) {
        ImGui::NewFrame(); ui::beginModalEnterFrame(ime);
        ImGui::Begin("Host"); draw(); ImGui::End(); ImGui::EndFrame();
    }
    int buttons(ui::DialogOptions options = {}, bool enabled = true) {
        const ui::DialogButton items[] = {{"Accept", "accept", ui::kPrimaryButton, enabled}, {"Cancel", "cancel"}};
        return ui::dialogButtons([](const char*) {}, items, options);
    }
    int modal(ui::DialogOptions options = {}, bool enabled = true) {
        int result = -1;
        if (ImGui::BeginPopupModal("Dialog", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            result = buttons(options, enabled); ImGui::EndPopup();
        }
        return result;
    }
    void open() { frame([&] { ImGui::OpenPopup("Dialog"); check(modal() == -1, "open must not submit"); }); frame([&] { modal(); }); }
};

int main() {
    for (auto key : {ImGuiKey_Enter, ImGuiKey_KeypadEnter}) {
        Harness h; h.open(); h.key(key, true);
        h.frame([&] {
            check(h.modal() == 0, "Enter selects primary");
            check(!ImGui::IsKeyPressed(key, false), "dialog Enter cannot leak to editor shortcuts");
        });
        for (int i = 0; i < 20; ++i) h.frame([&] { check(h.modal() == -1, "hold must not repeat"); });
        h.key(key, false); h.frame([&] { h.modal(); }); h.key(key, true);
        h.frame([&] { check(h.modal({1}) == 1, "explicit primary index"); });
    }
    for (int mode = 0; mode < 4; ++mode) {
        Harness h; h.open(); h.key(ImGuiKey_Enter, true);
        h.frame([&] {
            if (mode == 3) ImGui::BeginDisabled();
            check(h.modal(mode == 0 ? ui::DialogOptions{-1} : mode == 1 ?
                ui::DialogOptions{0, ui::DialogEnterPolicy::Disabled} : ui::DialogOptions{}, mode != 2) == -1,
                "disabled action never falls back");
            if (mode == 3) ImGui::EndDisabled();
        });
    }
    {
        Harness h; h.open(); h.key(ImGuiKey_Enter, true);
        h.frame([&] {
            if (ImGui::BeginPopupModal("Dialog")) {
                const ui::DialogButton stop[] = {{"Stop", "stop"}};
                int recorded = 0;
                check(ui::dialogButtons([&](const char*) { ++recorded; }, stop, ui::DialogOptions{-1}) == -1,
                      "progress dialog has no Enter action");
                check(recorded == 1, "progress Stop button is still drawn");
                ImGui::EndPopup();
            }
        });
    }
    {
        Harness h; h.key(ImGuiKey_Enter, true);
        h.frame([&] { ImGui::OpenPopup("Dialog"); check(h.modal() == -1, "opening Enter ignored"); });
        h.frame([&] { check(h.modal() == -1, "opening held Enter ignored"); });
    }
    {
        Harness h; h.key(ImGuiKey_Enter, true);
        h.frame([&] { check(h.buttons() == -1, "non-modal window ignored"); ImGui::OpenPopup("Menu");
            if (ImGui::BeginPopup("Menu")) { check(h.buttons() == -1, "non-modal popup ignored"); ImGui::EndPopup(); } });
    }
    for (auto modifier : {ImGuiMod_Ctrl, ImGuiMod_Shift, ImGuiMod_Alt, ImGuiMod_Super}) {
        Harness h; h.open(); h.key(static_cast<ImGuiKey>(modifier), true); h.key(ImGuiKey_Enter, true);
        h.frame([&] { check(h.modal() == -1, "modified Enter ignored"); });
    }
    {
        Harness h; h.open(); h.key(ImGuiKey_Enter, true);
        h.frame([&] { check(h.modal() == -1, "IME blocks Enter"); }, true);
        h.key(ImGuiKey_Enter, false); h.frame([&] { h.modal(); }); h.key(ImGuiKey_Enter, true);
        h.frame([&] { check(h.modal() == 0, "new press after IME accepted"); });
    }
    {
        Harness h; h.open(); h.key(ImGuiKey_Enter, true);
        h.frame([&] {
            if (ImGui::BeginPopupModal("Dialog")) {
                const ui::DialogButton close[] = {{"OK", "error-ok", ui::kPrimaryButton}};
                check(ui::dialogButtons([](const char*) {}, close) == 0, "single-button error dialog");
                ImGui::PushID("second-group");
                check(h.buttons() == -1, "one key consumed once across button groups");
                ImGui::PopID(); ImGui::EndPopup();
            }
        });
    }
    {
        Harness h; h.open();
        auto menu = [&](bool open) {
            if (ImGui::BeginPopupModal("Dialog")) {
                check(h.buttons() == -1, "child menu blocks parent default action");
                if (open) ImGui::OpenPopup("Menu");
                if (ImGui::BeginPopup("Menu")) { ImGui::TextUnformatted("choices"); ImGui::EndPopup(); }
                ImGui::EndPopup();
            }
        };
        h.frame([&] { menu(true); }); h.key(ImGuiKey_Enter, true); h.frame([&] { menu(false); });
    }
    {
        Harness h; h.open(); h.key(ImGuiKey_Enter, true);
        auto nested = [&](bool first, bool childPress) {
            if (ImGui::BeginPopupModal("Dialog")) {
                const int parent = h.buttons();
                check(parent == (first ? 0 : -1), "only top modal receives Enter");
                if (parent == 0) ImGui::OpenPopup("Child");
                if (ImGui::BeginPopupModal("Child")) {
                    check(h.buttons() == (childPress ? 0 : -1), "no Enter cascades to child");
                    ImGui::EndPopup();
                }
                ImGui::EndPopup();
            }
        };
        h.frame([&] { nested(true, false); }); h.frame([&] { nested(false, false); });
        h.key(ImGuiKey_Enter, false); h.frame([&] { nested(false, false); });
        h.key(ImGuiKey_Enter, true); h.frame([&] { nested(false, true); });
    }
    // The input is really focused and processed by ImGui, including deactivation
    // on EnterReturnsTrue and newline insertion in a multiline input.
    for (int mode = 0; mode < 5; ++mode) {
        Harness h; bool focus = true, test = false;
        auto input = [&] {
            if (ImGui::BeginPopupModal("Dialog")) {
                if (focus) { ImGui::SetKeyboardFocusHere(); focus = false; }
                if (mode == 2) ImGui::InputTextMultiline("Text", h.text, sizeof(h.text));
                else ImGui::InputText("Text", h.text, sizeof(h.text), mode == 0 ? ImGuiInputTextFlags_EnterReturnsTrue : 0);
                if (mode == 3 && test) check(ui::consumeModalInputEnter(), "search consumes Enter");
                const int result = h.buttons({0, mode == 1 || mode == 2 || mode == 4 ?
                    ui::DialogEnterPolicy::ConfirmSingleLine : ui::DialogEnterPolicy::RespectInput});
                if (test) check(result == (mode == 1 ? 0 : -1), "input Enter policy");
                ImGui::EndPopup();
            }
        };
        h.frame([&] { ImGui::OpenPopup("Dialog"); input(); });
        h.frame(input); h.frame(input);
        check(ImGui::GetCurrentContext()->ActiveId == ImGui::GetCurrentContext()->InputTextState.ID &&
              ImGui::GetCurrentContext()->ActiveId != 0, "input focus established");
        test = true; h.key(ImGuiKey_Enter, true); h.frame(input, mode == 4);
        if (mode == 2) check(std::string(h.text).find('\n') != std::string::npos, "multiline Enter inserts newline");
    }
    std::puts("PASS modal Enter routing, keypad, disabled defaults, hold, nesting, IME and text input policies");
}
