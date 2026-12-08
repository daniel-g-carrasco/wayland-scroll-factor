# The reload test loads the preload into a process named gnome-shell that
# links a fake libinput, so it needs neither a compositor nor input devices.
fake_libinput = shared_library(
  'input',
  'fake-libinput.c',
  soversion: '10'
)

reload_test = executable(
  'gnome-shell',
  'reload-test.c',
  link_with: fake_libinput
)

test(
  'preload live reload',
  reload_test,
  args: [wsf_preload_lib.full_path(), wsf_exe.full_path()],
  depends: [wsf_preload_lib, wsf_exe],
  is_parallel: false,
  timeout: 60
)
