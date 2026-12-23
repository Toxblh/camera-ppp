[CCode (cheader_filename = "camera.h")]
namespace Ppp {
	[CCode (cname = "PppFocus", cprefix = "PPP_FOCUS_", has_type_id = false)]
	public enum Focus { IDLE, SEEKING, LOCKED, FAILED }
	[CCode (cname = "PppMode", cprefix = "PPP_MODE_", has_type_id = false)]
	public enum Mode { PHOTO, NIGHT, TRIPOD, ASTRO }
	[CCode (cname = "PppDone", has_target = true, instance_pos = -1)]
	public delegate void Done (string path, string? error, double seconds, int used);
	[CCode (cname = "PppQuick", has_target = true, instance_pos = -1)]
	public delegate void Quick (GLib.Bytes rgb, int w, int h, int orientation);
	[CCode (cname = "PppDrafted", has_target = true, instance_pos = -1)]
	public delegate void Drafted (string path);
	[CCode (cname = "ppp_get_pending")]
	public int pending ();
	[Compact]
	[CCode (cname = "PppCamera", cprefix = "ppp_camera_", free_function = "ppp_camera_free")]
	public class Camera {
		[CCode (cname = "ppp_camera_new")]
		public Camera (bool front, bool video) throws GLib.Error;
		public uint get_sequence ();
		public string? get_failure ();
		public bool render (int w, int h) throws GLib.Error;
		public void release_gl ();
		public void focus_at (double x, double y);
		public void set_rotation (int quarter_turns);
		public void set_zoom (double zoom);
		public void set_brightness (double stops);
#if PPP_LOCK
		public void set_lock (bool on);
#endif
		public double get_progress ();
		public void move_lens (int position);
		public Focus get_focus ();
		public string describe ();
		public void set_quick ([CCode (delegate_target_pos = 1.1)] Quick fn);
		public void set_drafted ([CCode (delegate_target_pos = 1.1)] Drafted fn);
		public void calibrate ([CCode (scope = "async")] owned Done done);
		public bool record (string path, int orientation) throws GLib.Error;
		public void stop_recording ([CCode (scope = "async")] owned Done done);
		public void set_steadiness (int level);
		public double get_recorded ();
		public unowned string? get_trouble ();
		public void shoot (string path, int orientation, Mode mode, bool keep_raw, [CCode (scope = "async")] owned Done done);
	}
}
