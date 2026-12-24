/* Chips that open into a ruler under the thumb: zoom (logarithmic) and brightness (linear).
 *
 * Closed: a pill of chips, the active one shows the present value. A tap on a chip goes to its
 * value; press and hold, or a drag along the pill, opens the ruler and the same finger moves the
 * value from where it was (the finger need not be on the mark). Stops catch the mark and click.
 * The ruler closes by itself. Lying: along the lower edge, more to the right. Standing: along
 * the right edge, more upwards. When the phone lies on its side and the screen has not turned, more
 * is still upwards for the eye: see flipped. Drawn with Cairo on its own small surface; nothing moves unless
 * the finger does. */
public class CameraPpp.Dial : Sheet {
	public delegate string Format (double value);

	public signal void moved (double value);   /* by the finger or on the way to a chip */
	public signal void click ();               /* a stop was caught: one light buzz */

	public double value { get; set; }
	public bool vertical { get; set; }
	public bool open { get; private set; }
	public int turned { get; set; }            /* degrees for the letters: the phone on its side, the screen not rotated */

	private const int CHIP = 44;               /* touch target of a chip */
	private const int STRIP = 48;              /* the ruler across */
	private const int PAD = 28;                /* from the ends of the widget to the ends of the scale */
	private const int LONGEST = 312;
	private const double CATCH = 7;            /* px on either side of a stop */
	private const int HOLD_MS = 280;
	private const int CLOSE_MS = 1700;

	private double min;
	private double max;
	private bool log;
	private double[] stops;
	private int chips;
	private Format format;

	private Gtk.GestureDrag drag;
	private bool sliding;
	private int pressed_chip = -1;
	private double from;                       /* place on the scale, 0..1, when the slide began */
	private double offset;                     /* finger travel at that moment */
	private double travel;
	private int caught = -1;
	private uint hold;
	private uint closing;
	private uint moving;
	private double go_from;
	private double go_to;
	private int64 go_start;

	public Dial (double min, double max, bool log, double[] stops, int chips, owned Format format) {
		this.min = min;
		this.max = max;
		this.log = log;
		this.stops = stops;
		this.chips = chips;
		this.format = (owned) format;
		value = log ? min : 0;
		paint = draw;
		lay ();
		notify["vertical"].connect (lay);
		notify["value"].connect (queue_draw);
		notify["turned"].connect (queue_draw);
		notify["open"].connect (queue_draw);

		drag = new Gtk.GestureDrag ();
		drag.drag_begin.connect (on_begin);
		drag.drag_update.connect (on_update);
		drag.drag_end.connect (on_end);
		drag.cancel.connect (() => {
			forget_hold ();
			sliding = false;
			close_later ();
		});
		add_controller (drag);
		unmap.connect (() => {
			forget_hold ();
			stop_going ();
			if (closing != 0)
				Source.remove (closing);
			closing = 0;
			open = false;
		});
	}

	/* ---- for the window ---- */
	public void reveal () {
		if (!get_mapped ())
			return;
		open = true;
		close_later ();
	}

	public void close () {
		if (closing != 0)
			Source.remove (closing);
		closing = 0;
		sliding = false;
		open = false;
	}

	/* a short glide instead of a jump */
	public void go (double target) {
		stop_going ();
		go_from = value;
		go_to = target.clamp (min, max);
		if (!get_mapped () || Math.fabs (place (go_to) - place (go_from)) < 0.004) {
			put (go_to);
			return;
		}
		go_start = get_monotonic_time ();
		moving = add_tick_callback (() => {
			var t = ((get_monotonic_time () - go_start) / 170000.0).clamp (0, 1);
			var k = 1 - (1 - t) * (1 - t);
			put (amount (place (go_from) + (place (go_to) - place (go_from)) * k));
			if (t < 1)
				return Source.CONTINUE;
			moving = 0;
			return Source.REMOVE;
		});
	}

	private void put (double v) {
		value = v;
		moved (v);
	}

	/* closed, only the chips take touches: the picture around them stays free for focus taps */
	public override bool contains (double x, double y) {
		double a, c;
		where (x, y, out a, out c);
		if (open)
			return c < STRIP + 14 && a > lead () - PAD && a < lead () + scale () + PAD;
		var half = chips * CHIP / 2.0 + 2;
		return chips > 0 && c >= 0 && c < STRIP && Math.fabs (a - along () / 2.0) < half;
	}

	/* ---- geometry: `a` runs along the scale towards more, `c` from the screen edge into the picture ---- */
	private void lay () {
		var thick = STRIP + 62;
		content_width = vertical ? thick : 200;
		content_height = vertical ? 200 : thick;
		queue_resize ();
	}

	/* The screen's right side points down or to the left in the hand: the scale runs the other way. */
	private bool flipped {
		get {
			var t = (turned % 360 + 360) % 360;
			return !vertical && (t == 180 || t == 270);
		}
	}

	private int along () {
		return vertical ? get_height () : get_width ();
	}

	private double scale () {
		return double.min (along () - 2 * PAD, LONGEST);
	}

	private double lead () {
		return (along () - scale ()) / 2;
	}

	private void where (double x, double y, out double a, out double c) {
		a = vertical ? get_height () - y : flipped ? get_width () - x : x;
		c = vertical ? get_width () - x : get_height () - y;
	}

	private void spot (double a, double c, out double x, out double y) {
		x = vertical ? get_width () - c : flipped ? get_width () - a : a;
		y = vertical ? get_height () - a : get_height () - c;
	}

	private double place (double v) {
		return log ? Math.log (v / min) / Math.log (max / min) : (v - min) / (max - min);
	}

	private double amount (double p) {
		p = p.clamp (0, 1);
		return log ? min * Math.pow (max / min, p) : min + (max - min) * p;
	}

	private int chip_of (double v) {
		int k = 0;
		for (int i = 1; i < chips; i++)
			if (v >= stops[i] * 0.975)
				k = i;
		return k;
	}

	private int stop_near (double p, double reach) {
		for (int i = 0; i < stops.length; i++)
			if (Math.fabs (p - place (stops[i])) * scale () < reach)
				return i;
		return -1;
	}

	/* ---- the finger ---- */
	private void on_begin (double x, double y) {
		drag.set_state (Gtk.EventSequenceState.CLAIMED);
		stop_going ();
		if (closing != 0)
			Source.remove (closing);
		closing = 0;
		sliding = false;
		travel = 0;
		pressed_chip = -1;
		if (open)
			return;
		double a, c;
		where (x, y, out a, out c);
		pressed_chip = ((int) Math.floor ((a - along () / 2.0) / CHIP + chips / 2.0)).clamp (0, chips - 1);
		hold = Timeout.add (HOLD_MS, () => {
			hold = 0;
			open = true;
			slide ();
			click ();
			return Source.REMOVE;
		});
	}

	private void slide () {
		sliding = true;
		from = place (value);
		offset = travel;
		caught = stop_near (from, 0.5);
	}

	private void on_update (double dx, double dy) {
		travel = vertical ? -dy : flipped ? -dx : dx;
		if (!sliding) {
			if (Math.fabs (travel) < 9)
				return;
			forget_hold ();
			open = true;
			slide ();
		}
		var p = (from + (travel - offset) / scale ()).clamp (0, 1);
		var k = stop_near (p, CATCH);
		if (k >= 0)
			p = place (stops[k]);
		if (k >= 0 && k != caught)
			click ();
		caught = k;
		put (amount (p));
	}

	private void on_end (double dx, double dy) {
		forget_hold ();
		if (!sliding) {
			double x, y, a, c;
			drag.get_start_point (out x, out y);
			where (x, y, out a, out c);
			if (!open && pressed_chip >= 0) {
				/* the chip that already shows its own value has nothing to jump to: show the ruler instead */
				if (chip_of (value) == pressed_chip && Math.fabs (place (value) - place (stops[pressed_chip])) < 0.004)
					open = true;
				else
					go (stops[pressed_chip]);
				click ();
			} else if (open) {
				var p = ((a - lead ()) / scale ()).clamp (0, 1);
				var k = stop_near (p, 20);
				go (k >= 0 ? stops[k] : amount (p));
				click ();
			}
		}
		sliding = false;
		close_later ();
	}

	private void forget_hold () {
		if (hold != 0)
			Source.remove (hold);
		hold = 0;
	}

	private void stop_going () {
		if (moving != 0)
			remove_tick_callback (moving);
		moving = 0;
	}

	private void close_later () {
		if (closing != 0)
			Source.remove (closing);
		closing = 0;
		if (!open)
			return;
		closing = Timeout.add (CLOSE_MS, () => {
			if (sliding)
				return Source.CONTINUE;
			closing = 0;
			open = false;
			return Source.REMOVE;
		});
	}

	/* ---- drawing ---- */
	private void pill (Cairo.Context cr, double a0, double c0, double a1, double c1) {
		double x0, y0, x1, y1;
		spot (a0, c0, out x0, out y0);
		spot (a1, c1, out x1, out y1);
		var x = double.min (x0, x1), y = double.min (y0, y1), w = Math.fabs (x1 - x0), h = Math.fabs (y1 - y0), r = double.min (w, h) / 2;
		cr.new_sub_path ();
		cr.arc (x + w - r, y + r, r, -Math.PI / 2, 0);
		cr.arc (x + w - r, y + h - r, r, 0, Math.PI / 2);
		cr.arc (x + r, y + h - r, r, Math.PI / 2, Math.PI);
		cr.arc (x + r, y + r, r, Math.PI, 1.5 * Math.PI);
		cr.close_path ();
	}

	private void line (Cairo.Context cr, double a, double c0, double c1) {
		double x, y;
		spot (a, c0, out x, out y);
		cr.move_to (x, y);
		spot (a, c1, out x, out y);
		cr.line_to (x, y);
	}

	private void text (Cairo.Context cr, string s, double a, double c, double px, bool bold) {
		var l = create_pango_layout (s);
		var f = get_pango_context ().get_font_description ().copy ();
		f.set_absolute_size (px * Pango.SCALE);
		f.set_weight (bold ? Pango.Weight.BOLD : Pango.Weight.SEMIBOLD);
		l.set_font_description (f);
		var tabular = new Pango.AttrList ();
		tabular.insert (new Pango.AttrFontFeatures ("tnum=1"));
		l.set_attributes (tabular);
		int w, h;
		l.get_pixel_size (out w, out h);
		double x, y;
		spot (a, c, out x, out y);
		cr.save ();
		cr.translate (x, y);
		cr.rotate (turned * Math.PI / 180);
		cr.move_to (-w / 2.0, -h / 2.0);
		Pango.cairo_show_layout (cr, l);
		cr.restore ();
	}

	private void draw (Gtk.DrawingArea area, Cairo.Context cr, int w, int h) {
		if (!open) {
			if (chips == 0)
				return;
			var mid = along () / 2.0, half = chips * CHIP / 2.0, active = chip_of (value);
			cr.set_source_rgba (0, 0, 0, 0.38);
			pill (cr, mid - half - 1, 3, mid + half + 1, STRIP - 3);
			cr.fill ();
			for (int i = 0; i < chips; i++) {
				var a = mid - half + (i + 0.5) * CHIP;
				if (i == active) {
					cr.set_source_rgba (0, 0, 0, 0.55);
					pill (cr, a - 20, 4, a + 20, STRIP - 4);
					cr.fill ();
					cr.set_source_rgb (1, 0.85, 0.35);
					text (cr, format (value), a, STRIP / 2.0, 13, true);
				} else {
					cr.set_source_rgb (1, 1, 1);
					text (cr, format (stops[i]).replace ("×", ""), a, STRIP / 2.0, 13, false);
				}
			}
			return;
		}
		var a0 = lead (), len = scale (), at = a0 + place (value) * len;
		cr.set_source_rgba (0, 0, 0, 0.5);
		pill (cr, a0 - PAD + 2, 2, a0 + len + PAD - 2, STRIP - 2);
		cr.fill ();
		cr.set_line_cap (Cairo.LineCap.ROUND);
		cr.set_source_rgba (1, 1, 1, 0.5);
		cr.set_line_width (1.5);
		for (int i = 0; i + 1 < stops.length; i++)
			for (int j = 1; j < 4; j++)
				line (cr, a0 + place (stops[i] + (stops[i + 1] - stops[i]) * j / 4) * len, 30, 36);
		cr.stroke ();
		cr.set_line_width (2);
		var on = stop_near (place (value), 0.5);
		for (int i = 0; i < stops.length; i++) {
			var a = a0 + place (stops[i]) * len;
			if (i == on)
				cr.set_source_rgb (1, 0.85, 0.35);
			else
				cr.set_source_rgb (1, 1, 1);
			line (cr, a, 28, 38);
			cr.stroke ();
			text (cr, format (stops[i]).replace ("×", ""), a, 15, 12, false);
		}
		/* the mark, and the value beside the ruler where the thumb does not cover it */
		cr.set_source_rgb (1, 0.85, 0.35);
		cr.set_line_width (3);
		line (cr, at, 25, 42);
		cr.stroke ();
		var upright = vertical != (turned % 180 != 0); /* the letters run across the ruler */
		var half = upright ? 13.0 : 27.0, deep = upright ? 54.0 : 26.0;
		var b = at.clamp (half + 1, along () - half - 1);
		pill (cr, b - half, STRIP + 4, b + half, STRIP + 4 + deep);
		cr.fill ();
		cr.set_source_rgb (0, 0, 0);
		text (cr, format (value), b, STRIP + 4 + deep / 2, 14, true);
	}
}

/* A drawing area that lies on the picture. GTK keeps what a plain one draws as a recipe: with every camera picture under it the drawing
 * was painted again on the processor and uploaded, a third of the work of the main thread. A texture stays as long as nothing changes. */
public class CameraPpp.Sheet : Gtk.DrawingArea {
	public Gtk.DrawingAreaDrawFunc? paint;

	public override void snapshot (Gtk.Snapshot s) {
		int w = get_width (), h = get_height (), k = scale_factor;
		if (w < 1 || h < 1)
			return;
		var image = new Cairo.ImageSurface (ARGB32, w * k, h * k);
		image.set_device_scale (k, k);
		paint (this, new Cairo.Context (image), w, h);
		image.flush ();
		unowned uint8[] data = image.get_data ();
		data.length = image.get_stride () * h * k;
		s.append_texture (new Gdk.MemoryTexture (w * k, h * k, Gdk.MemoryFormat.B8G8R8A8_PREMULTIPLIED, new Bytes (data), image.get_stride ()), Graphene.Rect () { size = { w, h } });
	}
}

/* Turns its child on the spot: icons stay upright when the phone is on its side and the screen is not rotated. */
public class CameraPpp.Turn : Adw.Bin {
	public int angle { get; set; }

	public Turn (Gtk.Widget child) {
		Object (child: child);
		notify["angle"].connect (queue_draw);
	}

	public override void snapshot (Gtk.Snapshot s) {
		if (child == null)
			return;
		var c = Graphene.Point () { x = get_width () / 2f, y = get_height () / 2f };
		s.save ();
		s.translate (c);
		s.rotate (angle);
		s.translate (Graphene.Point () { x = -c.x, y = -c.y });
		snapshot_child (child, s);
		s.restore ();
	}
}
