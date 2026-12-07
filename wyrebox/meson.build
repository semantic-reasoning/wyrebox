# Thin daemon-client stack for out-of-process helpers (Dovecot plugin).
# Keep disjoint from wyrebox_sources so each .c is compiled once.
wyrebox_daemon_client_sources = files(
  'daemon/wyrebox-daemon-frame-io.c',
  'daemon/wyrebox-daemon-uds-client.c',
  'daemon/wyrebox-daemon-peer-credentials.c',
  'daemon/wyrebox-daemon-error.c',
  'daemon/wyrebox-daemon-error-frame.c',
  'daemon/wyrebox-daemon-response-frame.c',
  'daemon/wyrebox-daemon-stream-chunk-frame.c',
  'daemon/wyrebox-daemon-success-receipt.c',
  'daemon/wyrebox-daemon-request-identity.c',
  'daemon/wyrebox-daemon-user-keyword.c',
  'daemon/wyrebox-daemon-mailbox-list-request.c',
  'daemon/wyrebox-daemon-mailbox-list-result.c',
  'daemon/wyrebox-daemon-mailbox-select-request.c',
  'daemon/wyrebox-daemon-mailbox-select-result.c',
  'daemon/wyrebox-daemon-mailbox-status-request.c',
  'daemon/wyrebox-daemon-message-fetch-request.c',
  'daemon/wyrebox-daemon-message-search-request.c',
  'daemon/wyrebox-daemon-message-append-request.c',
  'daemon/wyrebox-daemon-memberships-copy-move-request.c',
  'daemon/wyrebox-daemon-memberships-expunge-request.c',
  'daemon/wyrebox-daemon-flag-keyword-update-request.c',
  'daemon/wyrebox-daemon-duckdb-query-template-request.c',
  'daemon/wyrebox-daemon-delivery-ingestion-request.c',
  'daemon/wyrebox-daemon-fact-mutation-request.c',
  'daemon/wyrebox-daemon-fact-batch-import-request.c',
  'daemon/wyrebox-daemon-mail-event-stream-request.c',
  'daemon/wyrebox-daemon-wirelog-predicate-query-request.c',
  'daemon/wyrebox-mailbox-guid-text.c',
  'dovecot/wyrebox-dovecot-daemon-client.c',
)

wyrebox_sources = files(
  'admin/wyrebox-admin-health.c',
  'admin/wyrebox-admin-main.c',
  'admin/wyrebox-admin-health-status.c',
  'admin/wyrebox-admin-readiness-status.c',
  'admin/wyrebox-admin-schema-version.c',
  'admin/wyrebox-admin-socket-status.c',
  'object-store/wyrebox-local-object-store.c',
  'backup/wyrebox-backup-manifest.c',
  'backup/wyrebox-backup-restore-plan.c',
  'backup/wyrebox-backup-set.c',
  'backup/wyrebox-backup-command.c',
  'backup/wyrebox-backup-tool-main.c',
  'daemon/wyrebox-daemon-mailbox-list-service.c',
  'daemon/wyrebox-daemon-derived-view-package.c',
  'daemon/wyrebox-daemon-derived-view-package-catalog.c',
  'daemon/wyrebox-daemon-export-request.c',
  'daemon/wyrebox-daemon-export-dataset-catalog.c',
  'daemon/wyrebox-daemon-export-job-request.c',
  'daemon/wyrebox-daemon-export-job-result.c',
  'daemon/wyrebox-daemon-export-schema.c',
  'daemon/wyrebox-daemon-export-range.c',
  'daemon/wyrebox-daemon-mailbox-catalog-duckdb.c',
  'daemon/wyrebox-daemon-derived-view-catalog.c',
  'daemon/wyrebox-daemon-mailbox-select-service.c',
  'daemon/wyrebox-daemon-mail-event.c',
  'daemon/wyrebox-daemon-mail-event-stream-service.c',
  'daemon/wyrebox-daemon-client-identity.c',
  'daemon/wyrebox-daemon-connection-session.c',
  'daemon/wyrebox-daemon-mailbox-list-dispatcher.c',
  'daemon/wyrebox-daemon-mailbox-select-dispatcher.c',
  'daemon/wyrebox-daemon-request-router.c',
  'daemon/wyrebox-daemon-message-fetch-dispatcher.c',
  'daemon/wyrebox-daemon-message-fetch-service.c',
  'daemon/wyrebox-daemon-message-search-dispatcher.c',
  'daemon/wyrebox-daemon-message-search-duckdb.c',
  'daemon/wyrebox-daemon-flag-keyword-update-journal.c',
  'daemon/wyrebox-daemon-test-counter.c',
  'daemon/wyrebox-daemon-memberships-copy-move-journal.c',
  'daemon/wyrebox-daemon-message-append-dispatcher.c',
  'daemon/wyrebox-daemon-message-append-journal.c',
  'daemon/wyrebox-daemon-message-append-service.c',
  'daemon/wyrebox-daemon-memberships-expunge-journal.c',
  'daemon/wyrebox-daemon-message-search-service.c',
  'daemon/wyrebox-daemon-duckdb-query-template-dispatcher.c',
  'daemon/wyrebox-daemon-duckdb-query-template-catalog.c',
  'daemon/wyrebox-daemon-duckdb-query-template-service.c',
  'daemon/wyrebox-daemon-wirelog-predicate-query-dispatcher.c',
  'daemon/wyrebox-daemon-wirelog-predicate-query-catalog.c',
  'daemon/wyrebox-daemon-wirelog-predicate-query-service.c',
  'daemon/wyrebox-daemon-delivery-ingestion-dispatcher.c',
  'daemon/wyrebox-daemon-delivery-materialization.c',
  'daemon/wyrebox-mailbox-identity-minter.c',
  'daemon/wyrebox-daemon-mailbox-identity-adoption.c',
  'daemon/wyrebox-daemon-fact-extraction.c',
  'daemon/wyrebox-daemon-exit-code.c',
  'daemon/wyrebox-daemon-delivery-ingestion-service.c',
  'daemon/wyrebox-daemon-flag-keyword-update-dispatcher.c',
  'daemon/wyrebox-daemon-flag-keyword-update-service.c',
  'daemon/wyrebox-daemon-memberships-copy-move-dispatcher.c',
  'daemon/wyrebox-daemon-memberships-copy-move-service.c',
  'daemon/wyrebox-daemon-memberships-expunge-dispatcher.c',
  'daemon/wyrebox-daemon-memberships-expunge-service.c',
  'daemon/wyrebox-daemon-config.c',
  'daemon/wyrebox-daemon-peer-account-authorizer.c',
  'daemon/wyrebox-daemon-fact-mutation-dispatcher.c',
  'daemon/wyrebox-daemon-fact-mutation-service.c',
  'daemon/wyrebox-daemon-fact-mutation-request-journal.c',
  'daemon/wyrebox-daemon-connection-server.c',
  'daemon/wyrebox-daemon-request-adapter.c',
  'daemon/wyrebox-daemon-runtime.c',
  'daemon/wyrebox-daemon-storage.c',
  'daemon/wyrebox-daemon-socket-listener.c',
  'duckdb/wyrebox-duckdb-shared.c',
  'duckdb/wyrebox-mailbox-identity-row.c',
  'postfix/wyrebox-postfix-lmtp-reply.c',
  'postfix/wyrebox-postfix-lmtp-session.c',
  'postfix/wyrebox-postfix-pipe-input.c',
  'postfix/wyrebox-postfix-pipe-outcome.c',
  'ingestion/wyrebox-delivery-materializer.c',
  'ingestion/wyrebox-delivery-fetcher.c',
  'ingestion/wyrebox-delivery-catchup.c',
  'ingestion/wyrebox-delivery-object-check.c',
  'ingestion/wyrebox-delivery-projection.c',
  'ingestion/wyrebox-delivery-replay-validator.c',
  'ingestion/wyrebox-rfc5322-date.c',
  'facts/wyrebox-deterministic-fact-extractor.c',
  'facts/wyrebox-fact-extraction-rules.c',
  'facts/wyrebox-fact-journal-snapshot.c',
  'facts/wyrebox-fact-reconciliation.c',
  'facts/wyrebox-fact-record.c',
  'schema/wyrebox-schema-metadata-store.c',
  'ingestion/wyrebox-eml-ingestor.c',
  'ingestion/wyrebox-eml-metadata.c',
  'maildir/wyrebox-maildir-scanner.c',
  'maildir/wyrebox-maildir-import-plan.c',
  'recovery/wyrebox-recovery-materialized-state.c',
  'journal/wyrebox-daemon-audit-payload.c',
  'journal/wyrebox-message-delivered-payload.c',
  'journal/wyrebox-derived-view-membership-changed-payload.c',
  'journal/wyrebox-facts-extracted-payload.c',
  'journal/wyrebox-flag-changed-payload.c',
  'journal/wyrebox-memberships-expunged-payload.c',
  'journal/wyrebox-memberships-copied-payload.c',
  'journal/wyrebox-message-appended-payload.c',
  'journal/wyrebox-mailbox-identity-assigned-payload.c',
  'journal/wyrebox-journal-event.c',
  'journal/wyrebox-journal-writer.c',
  'journal/wyrebox-journal-reader.c',
  'schema/wyrebox-schema-migration.c',
  'wirelog/wyrebox-derived-view-imap-name.c',
  'wirelog/wyrebox-derived-view-materializer.c',
  'wirelog/wyrebox-wirelog-rule-version.c',
)

wyrebox_build_config = configuration_data()
wyrebox_build_config.set10('WYREBOX_HAVE_DUCKDB', true)
wyrebox_build_config.set10('WYREBOX_DUCKDB_FROM_SUBPROJECT',
  duckdb_from_subproject)
wyrebox_build_config.set10('WYREBOX_HAVE_CAPNP_SERIALIZATION',
  capnp_serialization_found)
wyrebox_build_config.set10('WYREBOX_HAVE_DOVECOT_BACKEND',
  have_dovecot_backend)

configure_file(
  input: 'wyrebox-build-config.h.in',
  output: 'wyrebox-build-config.h',
  configuration: wyrebox_build_config,
)

wyrebox_inc = include_directories(
  '.',
  'backup',
  'admin',
  'object-store',
  'journal',
  'schema',
  'ingestion',
  'maildir',
  'recovery',
  'facts',
  'daemon',
  'dovecot',
  'duckdb',
  'postfix',
  'wirelog',
)

wyrebox_inc_paths = [wyrebox_inc]

wyrebox_daemon_client_link_deps = [
  glib_dep,
  gobject_dep,
  gio_dep,
  gio_unix_dep,
]

wyrebox_link_deps = [
  glib_dep,
  gobject_dep,
  gio_dep,
  gio_unix_dep,
  chronoid_dep.partial_dependency(compile_args: true, includes: true),
] + duckdb_deps

if capnp_serialization_found
  wyrebox_daemon_client_sources += [
    'daemon/wyrebox-daemon-capnp-codec.cc',
    daemon_api_capnp_schema,
  ]
  wyrebox_sources += [
    'postfix/wyrebox-postfix-lmtp-delivery-bridge.c',
  ]
  wyrebox_inc_paths += [daemon_api_capnp_schema_include]
  wyrebox_daemon_client_link_deps += [capnp_dep, kj_dep]
  wyrebox_link_deps += [capnp_dep, kj_dep]
endif

if wirelog_runtime_found
  wyrebox_sources += [
    'daemon/wyrebox-daemon-wirelog-predicate-query-service-wirelog.c',
    'daemon/wyrebox-daemon-wirelog-views.c',
    'wirelog/wyrebox-derived-view-materializer-wirelog.c',
    'wirelog/wyrebox-wirelog-derived-membership.c',
    'wirelog/wyrebox-wirelog-evaluation.c',
    'wirelog/wyrebox-wirelog-program.c',
    'wirelog/wyrebox-wirelog-rule-definition.c',
    'wirelog/wyrebox-wirelog-source.c',
  ]
  wyrebox_link_deps += [wirelog_dep]
endif

wyrebox_daemon_client_lib = static_library(
  'wyrebox-daemon-client',
  wyrebox_daemon_client_sources,
  include_directories: wyrebox_inc_paths,
  dependencies: wyrebox_daemon_client_link_deps,
)

wyrebox_daemon_client_dep = declare_dependency(
  include_directories: wyrebox_inc_paths,
  link_with: wyrebox_daemon_client_lib,
  dependencies: wyrebox_daemon_client_link_deps,
)

wyrebox_lib = static_library(
  'wyrebox',
  wyrebox_sources,
  include_directories: wyrebox_inc_paths,
  dependencies: wyrebox_link_deps,
  link_with: wyrebox_daemon_client_lib,
)

wyrebox_dep = declare_dependency(
  include_directories: wyrebox_inc_paths,
  link_with: [wyrebox_lib, wyrebox_daemon_client_lib],
  dependencies: wyrebox_link_deps,
)

wyrebox_admin = executable(
  'wyrebox-admin',
  'admin/wyrebox-admin-main.c',
  dependencies: [wyrebox_dep],
  install: true,
)

wyrebox_dovecot_plugin_module = []
if have_dovecot_backend and dovecot_uses_system_headers
  wyrebox_dovecot_plugin_module = shared_module(
    'wyrebox_plugin',
    'dovecot/wyrebox-dovecot-plugin.c',
    c_args: dovecot_backend_c_args + ['-fvisibility=hidden'],
    dependencies: [wyrebox_daemon_client_dep],
    link_args: ['-Wl,--exclude-libs,ALL'],
    name_prefix: '',
    install: false,
  )
endif

if capnp_serialization_found
  wyrebox_postfix_pipe = executable(
    'wyrebox-postfix-pipe',
    'postfix/wyrebox-postfix-pipe-main.c',
    dependencies: [wyrebox_dep],
    install: true,
  )
  wyrebox_postfix_lmtp = executable(
    'wyrebox-postfix-lmtp',
    'postfix/wyrebox-postfix-lmtp-main.c',
    dependencies: [wyrebox_dep],
    install: true,
  )
  wyrebox_postfix_lmtp_delivery = executable(
    'wyrebox-postfix-lmtp-delivery',
    'postfix/wyrebox-postfix-lmtp-delivery-main.c',
    dependencies: [wyrebox_dep],
    install: true,
  )
  wyreboxd = executable(
    'wyreboxd',
    'daemon/wyreboxd-main.c',
    dependencies: [wyrebox_dep, chronoid_dep],
    install: true,
  )
  wyrebox_backup_tool = executable(
    'wyrebox-backup-tool',
    'backup/wyrebox-backup-tool-main.c',
    dependencies: [wyrebox_dep],
    install: true,
  )

  wyrebox_postfix_pipe_master_cf_config = configuration_data()
  wyrebox_postfix_pipe_master_cf_config.set(
    'WYREBOX_POSTFIX_PIPE',
    join_paths(get_option('prefix'), get_option('bindir'),
      'wyrebox-postfix-pipe'),
  )

  wyrebox_postfix_pipe_master_cf = configure_file(
    input: '../examples/postfix/master.cf.wyrebox-pipe.in',
    output: 'master.cf.wyrebox-pipe',
    configuration: wyrebox_postfix_pipe_master_cf_config,
  )

  install_data(
    files(
      '../examples/postfix/README.md',
      '../examples/postfix/transport.wyrebox-pipe',
      '../examples/postfix/transport.wyrebox-pipe-regexp',
    ),
    wyrebox_postfix_pipe_master_cf,
    install_dir: join_paths(
      get_option('datadir'),
      'doc',
      meson.project_name(),
      'examples',
      'postfix',
    ),
  )
endif
