#include <switch.h>
#include "mm_redis.h"
#include "mm_config.h"
#include "mm_analysis.h"

SWITCH_MODULE_LOAD_FUNCTION(mod_mmtel_load);
SWITCH_MODULE_SHUTDOWN_FUNCTION(mod_mmtel_shutdown);
SWITCH_MODULE_DEFINITION(mod_mmtel, mod_mmtel_load, mod_mmtel_shutdown, NULL);

struct mm_globals {
	switch_memory_pool_t *pool;
};
struct mm_globals mm_globals;

SWITCH_STANDARD_APP(mmtel_inbound_function)
{
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR,
					  "mmtel_inbound: not implemented yet (data=%s)\n", data ? data : "");
}

SWITCH_STANDARD_API(mmtel_api_function)
{
	char *mydata, *argv[12] = { 0 };
	int argc;

	if (zstr(cmd)) {
		stream->write_function(stream, "-ERR usage: mmtel status|reload|flush_cache|analyze\n");
		return SWITCH_STATUS_SUCCESS;
	}
	mydata = strdup(cmd);
	argc = switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	(void)argc;

	if (!strcasecmp(argv[0], "status")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		stream->write_function(stream, "mod_mmtel: up\n");
		if (mm_redis_up()) stream->write_function(stream, "redis: connected (%s)\n", mm_redis_endpoint());
		else stream->write_function(stream, "redis: down (%s)\n", mm_redis_endpoint());
		if (gen) {
			stream->write_function(stream,
				"config: source=%s scscf-gateway=%s profile-cache-ttl=%d max-diversions=%d no-reply-timer=%d on-hss-failure=%s on-ocs-failure=%s default-domain=%s\n",
				gen->source, gen->st.scscf_gateway, gen->st.profile_cache_ttl,
				gen->st.max_diversions, gen->st.no_reply_timer,
				gen->st.on_hss_failure, gen->st.on_ocs_failure, gen->st.default_domain);
			if (gen->analysis) mm_analysis_status(gen->analysis, stream);
			mm_config_release(gen);
		} else {
			stream->write_function(stream, "config: none\n");
		}
	} else if (!strcasecmp(argv[0], "analyze")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		const char *number = argv[1];
		const char *cs = NULL, *pani = NULL;
		int is_called = 1;
		int i;
		mm_analysis_result_t res;

		if (!gen || !gen->analysis || zstr(number)) {
			stream->write_function(stream, "-ERR analyze unavailable (missing number or no number-analysis config)\n");
			if (gen) mm_config_release(gen);
		} else {
			for (i = 2; i < argc; i++) {
				if (!strcasecmp(argv[i], "calling")) is_called = 0;
				else if (!strcasecmp(argv[i], "called")) is_called = 1;
				else if (!strncasecmp(argv[i], "call-source=", 12)) cs = argv[i] + 12;
				else if (!strncasecmp(argv[i], "pani=", 5)) pani = argv[i] + 5;
			}
			mm_analysis_run(gen->analysis, number, is_called, cs, pani, &res);
			stream->write_function(stream,
				"number=%s digits=%s lrn=%s npdi=%d location=%s dn_set=%s member=%d plan=%s rule=%d normalized=%s category=%s\n",
				number, res.digits, res.lrn, res.npdi, res.location, res.dn_set,
				res.member, res.plan, res.rule_index, res.number, res.category);
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "reload")) {
		char err[256] = "";
		if (mm_config_load_and_swap(0, err, sizeof(err)) == SWITCH_STATUS_SUCCESS) {
			stream->write_function(stream, "+OK reloaded\n");
		} else {
			stream->write_function(stream, "-ERR reload failed (%s), kept previous config\n", err);
		}
	} else {
		stream->write_function(stream, "-ERR unknown subcommand\n");
	}
	switch_safe_free(mydata);
	return SWITCH_STATUS_SUCCESS;
}

SWITCH_MODULE_LOAD_FUNCTION(mod_mmtel_load)
{
	switch_application_interface_t *app_interface;
	switch_api_interface_t *api_interface;

	*module_interface = switch_loadable_module_create_module_interface(pool, modname);
	memset(&mm_globals, 0, sizeof(mm_globals));
	mm_globals.pool = pool;

	mm_config_init(pool);
	{
		/* bootstrap: redis params come from the same XML; if the XML is down
		 * at boot, defaults let us still reach redis for the config fallback */
		char host[64] = "127.0.0.1", prefix[32] = "mmtel";
		int rport = 6379, rtmo = 100, rpool = 8;
		const char *env;
		if ((env = getenv("MMTEL_REDIS_HOST"))) switch_snprintf(host, sizeof(host), "%s", env);
		if ((env = getenv("MMTEL_REDIS_PORT"))) rport = atoi(env);
		if ((env = getenv("MMTEL_REDIS_TIMEOUT_MS"))) rtmo = atoi(env);
		if ((env = getenv("MMTEL_REDIS_POOL_SIZE"))) rpool = atoi(env);
		if ((env = getenv("MMTEL_REDIS_KEY_PREFIX"))) switch_snprintf(prefix, sizeof(prefix), "%s", env);
		switch_xml_t bxml, bcfg;
		if ((bxml = switch_xml_open_cfg("mmtel.conf", &bcfg, NULL))) {
			switch_xml_t settings = switch_xml_child(bcfg, "settings"), param;
			if (settings) {
				for (param = switch_xml_child(settings, "param"); param; param = param->next) {
					const char *name = switch_xml_attr_soft(param, "name");
					const char *val = switch_xml_attr_soft(param, "value");
					if (!strcasecmp(name, "redis-host")) switch_snprintf(host, sizeof(host), "%s", val);
					else if (!strcasecmp(name, "redis-port")) rport = atoi(val);
					else if (!strcasecmp(name, "redis-timeout-ms")) rtmo = atoi(val);
					else if (!strcasecmp(name, "redis-pool-size")) rpool = atoi(val);
					else if (!strcasecmp(name, "redis-key-prefix")) switch_snprintf(prefix, sizeof(prefix), "%s", val);
				}
			}
			switch_xml_free(bxml);
		}
		mm_redis_init(pool, host, rport, rtmo, rpool, prefix);
	}
	{
		char err[256];
		if (mm_config_load_and_swap(1, err, sizeof(err)) != SWITCH_STATUS_SUCCESS) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "mmtel: config load failed: %s\n", err);
			return SWITCH_STATUS_GENERR;
		}
	}

	SWITCH_ADD_APP(app_interface, "mmtel_inbound", "MMTel AS inbound call pipeline",
				   "Run the MMTel service pipeline on an ISC leg",
				   mmtel_inbound_function, "direction=orig|term", SAF_SUPPORT_NOMEDIA);
	SWITCH_ADD_API(api_interface, "mmtel", "MMTel AS API", mmtel_api_function,
				   "status|reload|flush_cache [impu]|analyze <number> [calling|called] [call-source=<cs>] [pani=<hdr>]");
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "mmtel: module loaded\n");
	return SWITCH_STATUS_SUCCESS;
}

SWITCH_MODULE_SHUTDOWN_FUNCTION(mod_mmtel_shutdown)
{
	mm_config_shutdown();
	mm_redis_shutdown();
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "mmtel: shutdown complete\n");
	return SWITCH_STATUS_SUCCESS;
}
