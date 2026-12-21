/* A handful of switches in ~/.config/camera-ppp.ini. */
public class CameraPpp.Settings : Object {
	public bool grid { get; set; }
	public bool raw { get; set; }
	public bool details { get; set; }
	public int timer { get; set; }
	public int steadiness { get; set; default = 1; }
	public bool volume_keys { get; set; }

	private string path = Path.build_filename (Environment.get_user_config_dir (), "camera-ppp.ini");

	construct {
		var f = new KeyFile ();
		try {
			f.load_from_file (path, KeyFileFlags.NONE);
			grid = f.get_boolean ("camera", "grid");
			raw = f.get_boolean ("camera", "raw");
			details = f.get_boolean ("camera", "details");
			timer = f.get_integer ("camera", "timer").clamp (0, 2);
			steadiness = f.get_integer ("camera", "steadiness").clamp (0, 2);
			volume_keys = f.get_boolean ("camera", "volume-keys"); /* new keys last: an older file ends the reading here */
		} catch (Error e) {
			/* first start */
		}
		notify.connect (save);
	}

	public int seconds () {
		return timer == 2 ? 10 : timer == 1 ? 3 : 0;
	}

	private void save () {
		var f = new KeyFile ();
		f.set_boolean ("camera", "grid", grid);
		f.set_boolean ("camera", "raw", raw);
		f.set_boolean ("camera", "details", details);
		f.set_integer ("camera", "timer", timer);
		f.set_integer ("camera", "steadiness", steadiness);
		f.set_boolean ("camera", "volume-keys", volume_keys);
		try {
			DirUtils.create_with_parents (Environment.get_user_config_dir (), 0700);
			f.save_to_file (path);
		} catch (Error e) {
			warning ("settings: %s", e.message);
		}
	}
}
