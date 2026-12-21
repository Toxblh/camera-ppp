public class CameraPpp.App : Adw.Application {
	public App () {
		Object (application_id: "ru.toxblh.CameraPPP", flags: ApplicationFlags.DEFAULT_FLAGS);
	}

	protected override void startup () {
		base.startup ();
		style_manager.color_scheme = Adw.ColorScheme.FORCE_DARK;
		var css = new Gtk.CssProvider ();
		css.load_from_resource ("/ru/toxblh/CameraPPP/style.css");
		Gtk.StyleContext.add_provider_for_display (Gdk.Display.get_default (), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION);
		var quit = new SimpleAction ("quit", null);
		quit.activate.connect (() => active_window?.close ());
		add_action (quit);
		set_accels_for_action ("app.quit", { "<primary>q" });
		set_accels_for_action ("win.shoot", { "space", "Return", "AudioRaiseVolume", "AudioLowerVolume" });
	}

	protected override void activate () {
		(active_window ?? new Window (this)).present ();
	}

	public static int main (string[] args) {
		/* the viewfinder imports camera buffers into GLES textures */
		Environment.set_application_name ("Camera-PPP");
		return new App ().run (args);
	}
}
