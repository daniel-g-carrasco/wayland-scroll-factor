test_python = find_program('python3')
input_fixture = shared_library('wsf-test-input', 'libinput.c')
event_reader = executable('gnome-shell', 'event-reader.c', link_with: input_fixture)
test(
  'lifecycle, factors and preload',
  test_python,
  args: [
    files('regressions.py'),
    wsf_cli,
    wsf_preload,
    event_reader,
    hyprland_enabled ? 'hyprland' : 'gnome',
  ],
  timeout: 60
)
