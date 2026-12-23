wsf_inc = include_directories('../src')

wsf_cli = executable(
  'wsf',
  ['wsf.c', 'wsf_session.c', 'wsf_uninstall.c'] + wsf_common,
  include_directories: wsf_inc,
  dependencies: [dl_dep],
  c_args: [wsf_libdir_define, wsf_version_define],
  install: true,
  install_dir: join_paths(get_option('prefix'), get_option('bindir'))
)

# The launcher shims below only exist to wrap Hyprland sessions, so the
# whole set (including wsf-session-wrapper) ships with the opt-in
# Hyprland module.
if hyprland_enabled
  hyprland_shim_conf = configuration_data()
  hyprland_shim_conf.set('WSF_LIBDIR', wsf_libdir)
  hyprland_shim_conf.set('WSF_BINDIR', join_paths(get_option('prefix'), get_option('bindir')))

  configure_file(
    input: 'wsf-hyprland.in',
    output: 'wsf-hyprland',
    configuration: hyprland_shim_conf,
    install: true,
    install_dir: join_paths(get_option('prefix'), get_option('bindir')),
    install_mode: 'rwxr-xr-x'
  )

  configure_file(
    input: 'wsf-session-wrapper.in',
    output: 'wsf-session-wrapper',
    configuration: hyprland_shim_conf,
    install: true,
    install_dir: join_paths(get_option('prefix'), get_option('bindir')),
    install_mode: 'rwxr-xr-x'
  )

  configure_file(
    input: 'wsf-start-hyprland.in',
    output: 'wsf-start-hyprland',
    configuration: hyprland_shim_conf,
    install: true,
    install_dir: join_paths(get_option('prefix'), get_option('bindir')),
    install_mode: 'rwxr-xr-x'
  )
endif
