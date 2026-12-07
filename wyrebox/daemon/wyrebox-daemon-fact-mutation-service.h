#pragma once

#include "wyrebox-daemon-delivery-materialization.h"
#include "wyrebox-daemon-fact-batch-import-request.h"
#include "wyrebox-daemon-fact-mutation-request.h"
#include "wyrebox-daemon-request-identity.h"
#include "wyrebox-daemon-response-frame.h"
#include "wyrebox-daemon-derived-view-catalog.h"
#include "wyrebox-derived-view-materializer.h"

#include <glib-object.h>

/* *INDENT-OFF* */
G_BEGIN_DECLS

#define WYREBOX_TYPE_DAEMON_FACT_MUTATION_SERVICE \
  (wyrebox_daemon_fact_mutation_service_get_type())

G_DECLARE_FINAL_TYPE (WyreboxDaemonFactMutationService,
    wyrebox_daemon_fact_mutation_service,
    WYREBOX,
    DAEMON_FACT_MUTATION_SERVICE,
    GObject)

WyreboxDaemonFactMutationService *wyrebox_daemon_fact_mutation_service_new (
    WyreboxJournalWriter *journal_writer);

/*
 * Called with the account scope after a fact mutation or batch import and its
 * audit record are durably journaled, before the success response is built.
 */
typedef void (*WyreboxDaemonFactMutationCommitFunc) (
    const char *scope_id,
    gpointer user_data);

/*
 * Installs @hook, replacing any previous one. Takes ownership of @user_data
 * and releases it with @user_data_destroy when replaced or finalized.
 */
void wyrebox_daemon_fact_mutation_service_set_commit_hook (
    WyreboxDaemonFactMutationService *self,
    WyreboxDaemonFactMutationCommitFunc hook,
    gpointer user_data,
    GDestroyNotify user_data_destroy);

/*
 * Makes the configured derived-view materialization give each view its
 * mailbox identity (ADR 0008). Without it the views are written without one,
 * and the catalog reports them as temporarily unavailable until a Wirelog
 * refresh or startup adoption supplies it; wyreboxd must install it before it
 * configures the fact-mutation view path.
 *
 * Each materialization then runs under @materialization's lock, through
 * wyrebox_daemon_delivery_materialization_run_exclusive(), with @func
 * installed as the materializer's identity function, so a view's identity
 * row is written in the same DuckDB transaction as its derived_views row. The
 * materialization runs after the fact and audit records are appended, with
 * no lock held except the daemon mutation route lock, so the ADR 0008 lock
 * order holds. Must therefore not be reached from a refresh, extract, or
 * exclusive function of @materialization.
 *
 * Call before the service is shared between threads. Replaces any previous
 * identity function.
 *
 * @materialization: (transfer none): a reference is kept.
 * @func: identity function, for example
 *   wyrebox_daemon_mailbox_identity_mint_derived_view().
 * @user_data: (closure func): data for @func; owned by @self when @destroy is
 *   set.
 * @destroy: (nullable): frees @user_data when replaced or finalized. The
 *   previous data is freed after the new function is installed.
 */
void wyrebox_daemon_fact_mutation_service_set_view_identity (
    WyreboxDaemonFactMutationService *self,
    WyreboxDaemonDeliveryMaterialization *materialization,
    WyreboxDerivedViewIdentityFunc func,
    gpointer user_data,
    GDestroyNotify destroy);

gboolean wyrebox_daemon_fact_mutation_service_configure_wirelog_derived_view (
    WyreboxDaemonFactMutationService *self,
    const char *journal_root_dir,
    const char *catalog_path,
    GError **error);

gboolean wyrebox_daemon_fact_mutation_service_register_wirelog_derived_view (
    WyreboxDaemonFactMutationService *self,
    const char *view_id,
    const char *imap_name,
    const char *definition_ref,
    const char *rules_source,
    const char *relation_name,
    GError **error);

gboolean wyrebox_daemon_fact_mutation_service_enable_wirelog_derived_view (
    WyreboxDaemonFactMutationService *self,
    const char *view_id,
    GError **error);

gboolean wyrebox_daemon_fact_mutation_service_disable_wirelog_derived_view (
    WyreboxDaemonFactMutationService *self,
    const char *view_id,
    GError **error);

/*
 * Materializes the configured derived views for @scope_id, with the locking
 * described for wyrebox_daemon_fact_mutation_service_set_view_identity().
 */
gboolean wyrebox_daemon_fact_mutation_service_catch_up_wirelog_derived_view (
    WyreboxDaemonFactMutationService *self,
    const char *scope_id,
    GError **error);

gboolean wyrebox_daemon_fact_mutation_service_handle_identity (
    WyreboxDaemonFactMutationService *self,
    const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonFactMutationRequest *request,
    WyreboxDaemonResponseFrame *out_frame,
    GError **error);

gboolean wyrebox_daemon_fact_mutation_service_handle_batch_identity (
    WyreboxDaemonFactMutationService *self,
    const WyreboxDaemonRequestIdentity *identity,
    const WyreboxDaemonFactBatchImportRequest *request,
    WyreboxDaemonResponseFrame *out_frame,
    GError **error);

G_END_DECLS
/* *INDENT-ON* */
