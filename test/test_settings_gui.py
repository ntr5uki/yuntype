"""Exercise the installed GTK application in an isolated D-Bus/Xvfb session."""

import runpy
import sys


def main():
    settings = runpy.run_path(sys.argv[1], run_name="yuntype_settings")
    app = settings["SettingsApp"]()
    assert app.register(None)
    window = settings["SettingsWindow"](app)
    window.present()
    assert window.get_icon_name() == app.get_application_id()
    theme = settings["Gtk"].IconTheme.get_for_display(window.get_display())
    assert theme.has_icon(window.get_icon_name())
    assert window.stack.get_visible_child_name() == "sentence"
    window.show_page("models")
    assert window.stack.get_visible_child_name() == "models"
    window.fill_models(["old-1", "old-2"], "")
    window.fill_models(["new"], "")
    assert window.model_list.get_row_at_index(0).model_id == "new"
    assert window.model_list.get_row_at_index(1) is None
    window.close()
    print("Settings GUI smoke test passed")


if __name__ == "__main__":
    main()
