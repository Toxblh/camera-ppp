project('camera-ppp', ['c', 'vala'], version: '1.1.0', license: 'GPL-3.0-or-later', meson_version: '>= 1.0',
  default_options: ['buildtype=release', 'c_std=gnu11', 'warning_level=1'])
cc = meson.get_compiler('c')
gnome = import('gnome')
res = gnome.compile_resources('ppp-resources', 'data/camera-ppp.gresource.xml', source_dir: 'data', c_name: 'ppp')
fast = ['-O3', '-ffast-math', '-Wno-misleading-indentation']
if host_machine.cpu_family() == 'aarch64'
  fast += cc.get_supported_arguments('-mcpu=cortex-a72', '-mlow-precision-div', '-mlow-precision-sqrt')
endif
engine = static_library('engine', 'src/process.c', 'src/process-front.c', 'src/camera.c', 'src/video.c', 'src/steady.c', 'src/gyro.c', 'src/astro.c', 'src/darkcal.c', 'src/ultrahdr.c', c_args: fast,
  dependencies: [dependency('gio-2.0'), dependency('epoxy'), dependency('libjpeg'), dependency('threads'), dependency('gstreamer-app-1.0'), dependency('gstreamer-video-1.0'), cc.find_library('m')])
# the interface holds focus and exposure for good as soon as the engine can (see Viewfinder.hold_at)
hold = import('fs').read('src/camera.h').contains('ppp_camera_set_lock') ? ['--define=PPP_LOCK'] : []
executable('camera-ppp', 'src/main.vala', 'src/window.vala', 'src/viewfinder.vala', 'src/dial.vala', 'src/settings.vala', 'src/ppp.vapi', res, include_directories: include_directories('src'), vala_args: hold,
  dependencies: [declare_dependency(link_with: engine),
    dependency('gtk4', version: '>= 4.12'), dependency('libadwaita-1', version: '>= 1.4'), dependency('gdk-pixbuf-2.0'),
    cc.find_library('m')], install: true)
configure_file(input: 'data/ru.toxblh.CameraPPP.desktop', output: 'ru.toxblh.CameraPPP.desktop', configuration: {'bindir': get_option('prefix') / get_option('bindir')},
  install: true, install_dir: get_option('datadir') / 'applications')
install_data('data/ru.toxblh.CameraPPP.svg', install_dir: get_option('datadir') / 'icons/hicolor/scalable/apps')
install_data('data/ru.toxblh.CameraPPP.metainfo.xml', install_dir: get_option('datadir') / 'metainfo')
