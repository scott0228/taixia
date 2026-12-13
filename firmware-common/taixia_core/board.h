#pragma once

namespace taixia {

// ESP32-C3 SuperMini antenna fixes: lower TX power, disable Wi-Fi power save.
void apply_supermini_wifi_fixes();

// Polls CONFIG_TAIXIA_FACTORY_RESET_GPIO (active low); invokes on_long_press once
// after a 5 s hold and keeps polling. Never returns.
[[noreturn]] void run_factory_reset_button_loop(void (*on_long_press)());

}  // namespace taixia
