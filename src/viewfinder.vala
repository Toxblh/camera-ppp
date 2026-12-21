/* The live picture with everything drawn on it: focus ring, brightness, grid, countdown. */
public class CameraPpp.Viewfinder : Adw.Bin {
	public signal void swiped (int direction);
	public signal void zoomed (double zoom);
	public signal void broken (string message);

	public unowned Ppp.Camera? camera;
	public Settings settings { get; construct; }
	public int countdown { get; set; }

	private Gtk.GLArea area;
	private Gtk.DrawingArea glass;
	private double tap_x = -1;
	private double tap_y;
	private int64 tap_time;
	private double ev;
	private double ev_start;
	private bool ev_drag;
	private bool pinching;
	private double zoom = 1;
	private double zoom_start = 1;
	private int64 blink_until;

	public Viewfinder (Settings settings) {
		Object (settings: settings);
	}

	construct {
		add_css_class ("viewfinder");
		overflow = HIDDEN;
		area = new Gtk.GLArea () { hexpand = true, vexpand = true, auto_render = false, allowed_apis = Gdk.GLAPI.GLES };
		area.render.connect (render);
		area.unrealize.connect (release);
		glass = new Gtk.DrawingArea () { can_target = false };
		glass.set_draw_func (draw);
		var layers = new Gtk.Overlay () { child = area };
		layers.add_overlay (glass);
		child = layers;

		var drag = new Gtk.GestureDrag ();
		drag.drag_begin.connect (() => {
			ev_start = ev;
			ev_drag = false;
		});
		drag.drag_update.connect ((dx, dy) => {
			if (pinching || tap_x < 0 || camera == null)
				return;
			if (!ev_drag && Math.fabs (dy) > 14 && Math.fabs (dy) > Math.fabs (dx) * 1.5)
				ev_drag = true;
			if (!ev_drag)
				return;
			ev = (ev_start - dy / 90).clamp (-2, 2);
			tap_time = get_monotonic_time ();
			camera.set_brightness (ev);
		});
		drag.drag_end.connect ((dx, dy) => {
			if (pinching || ev_drag)
				return;
			double x, y;
			drag.get_start_point (out x, out y);
			if (Math.hypot (dx, dy) < 14)
				focus_at (x, y);
			else if (Math.fabs (dx) > 50 && Math.fabs (dx) > Math.fabs (dy) * 1.5)
				swiped (dx < 0 ? 1 : -1);
		});
		add_controller (drag);

		var pinch = new Gtk.GestureZoom ();
		pinch.begin.connect (() => {
			pinching = true;
			zoom_start = zoom;
		});
		pinch.scale_changed.connect ((s) => set_zoom (zoom_start * s));
		pinch.end.connect (() => Timeout.add (150, () => {
			pinching = false;
			return Source.REMOVE;
		}));
		add_controller (pinch);

		settings.notify["grid"].connect (glass.queue_draw);
		notify["countdown"].connect (glass.queue_draw);
	}

	/* x and y in widget pixels */
	public void focus_at (double x, double y) {
		if (camera == null)
			return;
		tap_x = x;
		tap_y = y;
		tap_time = get_monotonic_time ();
		ev = 0;
		camera.set_brightness (0);
		camera.focus_at (x / get_width (), y / get_height ());
		glass.queue_draw ();
	}

	public void set_zoom (double z) {
		zoom = z.clamp (1, 8);
		if (camera != null)
			camera.set_zoom (zoom);
		zoomed (zoom);
	}

	public void blink () {
		blink_until = get_monotonic_time () + 90000;
		glass.queue_draw ();
		Timeout.add (100, () => {
			glass.queue_draw ();
			return Source.REMOVE;
		});
	}

	public void frame () {
		area.queue_render ();
		if (tap_x >= 0)
			glass.queue_draw ();
	}

	public void attach (Ppp.Camera c) {
		camera = c;
		c.set_zoom (zoom);
		ev = 0;
		tap_x = -1;
	}

	/* textures refer to camera buffers: drop them first */
	public void release () {
		if (camera != null && area.get_realized ()) {
			area.make_current ();
			if (area.get_error () == null)
				camera.release_gl ();
		}
		camera = null;
	}

	private bool render () {
		if (camera == null)
			return true;
		try {
			camera.render (area.get_width () * area.scale_factor, area.get_height () * area.scale_factor);
		} catch (Error e) {
			var text = e.message;
			Idle.add (() => {
				broken (text);
				return Source.REMOVE;
			});
		}
		return true;
	}

	private void draw (Gtk.DrawingArea a, Cairo.Context cr, int w, int h) {
		if (settings.grid) {
			cr.set_source_rgba (1, 1, 1, 0.35);
			cr.set_line_width (1);
			for (int i = 1; i < 3; i++) {
				cr.move_to (Math.round (w * i / 3.0) + 0.5, 0);
				cr.rel_line_to (0, h);
				cr.move_to (0, Math.round (h * i / 3.0) + 0.5);
				cr.rel_line_to (w, 0);
			}
			cr.stroke ();
		}
		if (countdown > 0) {
			var l = create_pango_layout (countdown.to_string ());
			l.set_font_description (Pango.FontDescription.from_string ("Sans 72"));
			int lw, lh;
			l.get_pixel_size (out lw, out lh);
			cr.set_source_rgba (1, 1, 1, 0.9);
			cr.move_to ((w - lw) / 2, (h - lh) / 2);
			Pango.cairo_show_layout (cr, l);
		}
		draw_focus (cr, w, h);
		if (get_monotonic_time () < blink_until) {
			cr.set_source_rgba (0, 0, 0, 0.8);
			cr.paint ();
		}
	}

	private void draw_focus (Cairo.Context cr, int w, int h) {
		if (camera == null || tap_x < 0)
			return;
		var age = (get_monotonic_time () - tap_time) / 1e6;
		var state = camera.get_focus ();
		if (age > 3 && state != SEEKING) {
			tap_x = -1;
			return;
		}
		var alpha = (3 - age).clamp (0.3, 1);
		if (state == FAILED)
			cr.set_source_rgba (1, 0.45, 0.4, alpha);
		else
			cr.set_source_rgba (1, 1, 1, alpha);
		cr.set_line_width (state == SEEKING ? 1.5 : 2.5);
		cr.arc (tap_x, tap_y, 32 + 14 * Math.fmax (0, 1 - age * 5), 0, 2 * Math.PI);
		cr.stroke ();

		/* brightness: a sun on a rail, on the side with more room */
		var x = tap_x < w - 80 ? tap_x + 58 : tap_x - 58;
		var y0 = tap_y.clamp (76, h - 76);
		var sun = y0 - ev * 30;
		cr.set_source_rgba (1, 0.85, 0.35, alpha);
		cr.set_line_width (1.5);
		cr.move_to (x, y0 - 64);
		cr.line_to (x, Math.fmax (y0 - 64, sun - 14));
		cr.move_to (x, Math.fmin (y0 + 64, sun + 14));
		cr.line_to (x, y0 + 64);
		cr.stroke ();
		cr.arc (x, sun, 4.5, 0, 2 * Math.PI);
		cr.fill ();
		for (int i = 0; i < 8; i++) {
			var t = i * Math.PI / 4;
			cr.move_to (x + 7 * Math.cos (t), sun + 7 * Math.sin (t));
			cr.line_to (x + 10 * Math.cos (t), sun + 10 * Math.sin (t));
		}
		cr.stroke ();
	}
}
