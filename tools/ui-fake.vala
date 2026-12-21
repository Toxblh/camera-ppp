/* tools/ui-shots.sh: the real window on a computer, driven through its own actions, pictures of it in PNG files.
 * Script in PPP_UI: steps separated by spaces, NAME=VALUE activates an action (i, d, x,y by its type),
 * +MS waits, @NAME saves a picture, ?X,Y names the widget a touch there would reach (parts of the window). */
class Shots : Adw.Application {
	private CameraPpp.Window window;
	private string[] steps;
	private int at;

	Shots () {
		Object (application_id: "ru.toxblh.CameraPPP", flags: ApplicationFlags.NON_UNIQUE);
	}

	protected override void startup () {
		base.startup ();
		style_manager.color_scheme = Adw.ColorScheme.FORCE_DARK;
		var css = new Gtk.CssProvider ();
		css.load_from_resource ("/ru/toxblh/CameraPPP/style.css");
		Gtk.StyleContext.add_provider_for_display (Gdk.Display.get_default (), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION);
	}

	protected override void activate () {
		window = new CameraPpp.Window (this);
		var size = (Environment.get_variable ("PPP_UI_SIZE") ?? "360x720").split ("x");
		window.set_default_size (int.parse (size[0]), int.parse (size[1]));
		window.present ();
		steps = (Environment.get_variable ("PPP_UI") ?? "+1500 @start").split (" ");
		Timeout.add (1200, next);
	}

	private bool next () {
		if (at >= steps.length) {
			quit ();
			return Source.REMOVE;
		}
		var s = steps[at++];
		uint wait = 30;
		if (s.has_prefix ("+"))
			wait = int.parse (s.substring (1));
		else if (s.has_prefix ("@"))
			save (s.substring (1));
		else if (s.has_prefix ("?")) {
			/* what a touch at this place of the window would reach */
			var q = s.substring (1).split (",");
			var hit = window.pick (double.parse (q[0]) * window.get_width (), double.parse (q[1]) * window.get_height (), Gtk.PickFlags.DEFAULT);
			print ("%s -> %s\n", s, hit != null ? hit.get_type ().name () : "nothing");
		}
		else {
			var p = s.split ("=");
			var type = window.get_action_parameter_type (p[0]);
			Variant? v = null;
			if (type != null && type.equal (VariantType.INT32))
				v = new Variant.int32 (int.parse (p[1]));
			else if (type != null && type.equal (VariantType.DOUBLE))
				v = new Variant.double (double.parse (p[1]));
			else if (type != null && type.equal (VariantType.BOOLEAN))
				v = new Variant.boolean (p[1] == "1");
			else if (type != null)
				v = new Variant ("(dd)", double.parse (p[1].split (",")[0]), double.parse (p[1].split (",")[1]));
			window.activate_action (p[0], v);
		}
		Timeout.add (wait, next);
		return Source.REMOVE;
	}

	private void save (string name) {
		var snapshot = new Gtk.Snapshot ();
		snapshot.scale (2, 2); /* the phone's screen has two pixels to a point */
		new Gtk.WidgetPaintable (window).snapshot (snapshot, window.get_width (), window.get_height ());
		var node = snapshot.to_node ();
		var path = Path.build_filename (Environment.get_variable ("PPP_UI_OUT") ?? ".", name + ".png");
		window.get_renderer ().render_texture (node, null).save_to_png (path);
		print ("%s %dx%d\n", path, window.get_width (), window.get_height ());
	}

	static int main (string[] args) {
		Environment.set_application_name ("Camera-PPP");
		return new Shots ().run (args);
	}
}
