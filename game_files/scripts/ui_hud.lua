-- UI script of ui/hud.ui and ui/settings.ui: the settings are kept in the save file "settings".
-- on_open(layout) runs when a layout opens; actions "call:<name>" call the functions below
-- with (widget, value, layout).

local function load_settings()
    local s = save.read("settings") or {}
    ui.set("show_help", s.show_help ~= false)
    ui.set("show_clock", s.show_clock ~= false)
    if s.volume then ui.set("$volume", s.volume) end
end

function on_open(layout)
    if layout == "ui/hud.ui" then load_settings() end
end

function save_settings(widget, value, layout)
    save.write("settings", {
        show_help = ui.get("show_help") ~= false,
        show_clock = ui.get("show_clock") ~= false,
        volume = ui.get("$volume"),
    })
end
