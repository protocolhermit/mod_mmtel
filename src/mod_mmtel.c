#include <switch.h>
#include "mm_redis.h"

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
	char *mydata, *argv[8] = { 0 };
	int argc;

	if (zstr(cmd)) {
		stream->write_function(stream, "-ERR usage: mmtel status|reload|flush_cache|analyze\n");
		return SWITCH_STATUS_SUCCESS;
	}
	mydata = strdup(cmd);
	argc = switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));
	(void)argc;

	if (!strcasecmp(argv[0], "status")) {
		stream->write_function(stream, "mod_mmtel: up\n");
		if (mm_redis_up()) stream->write_function(stream, "redis: connected (%s)\n", mm_redis_endpoint());
		else stream->write_function(stream, "redis: down (%s)\n", mm_redis_endpoint());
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

	mm_redis_init(pool, "127.0.0.1", 6390, 100, 8, "mmtel");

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
	mm_redis_shutdown();
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "mmtel: shutdown complete\n");
	return SWITCH_STATUS_SUCCESS;
}
