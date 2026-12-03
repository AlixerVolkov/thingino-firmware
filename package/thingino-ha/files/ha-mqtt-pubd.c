/*
 * ha-mqtt-pubd - persistent MQTT publisher for thingino-ha
 *
 * Holds a single MQTT connection to the broker and publishes messages on
 * behalf of the HA shell scripts. Without this, every state or discovery
 * message forks a fresh mosquitto_pub process and pays a TCP connect +
 * CONNECT + teardown round trip per message. On a single-core camera that
 * is measurable churn every poll cycle.
 *
 * Broker settings are read from the environment exported by ha-common:
 * HA_MQTT_HOST, HA_MQTT_PORT, HA_MQTT_USER, HA_MQTT_PASS, HA_MQTT_SSL,
 * HA_MQTT_TLS_SKIP_VERIFY, HA_MQTT_CLIENT_PREFIX, HA_CAMERA_ID.
 *
 * Reads commands from a FIFO (argv[1]), one per line:
 *
 *     <retain>\t<topic>\t<payload-file>\n
 *
 * <retain> is '0' or '1'. The payload is read from <payload-file>, which
 * is unlinked after the publish attempt regardless of outcome so /tmp is
 * never left accumulating stale files.
 */

#include <errno.h>
#include <fcntl.h>
#include <mosquitto.h>
#define MBEDTLS_ALLOW_PRIVATE_ACCESS
#include <mbedtls/x509_crt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_PAYLOAD (1 << 22) /* 4 MiB, generous for base64 snapshots */
#define CONNECT_TIMEOUT_MS 5000
#define KEEPALIVE_S 30
#define READY_FILE "/run/ha/mqtt-pub.ready"

static struct mosquitto *mosq;
static volatile sig_atomic_t connected;
static volatile sig_atomic_t quitting;
static int acked_mid = -1;

static void set_ready(bool ready)
{
	if (!ready) {
		unlink(READY_FILE);
		return;
	}
	FILE *f = fopen(READY_FILE, "w");
	if (f) {
		fputs("connected\n", f);
		fclose(f);
	}
}

static void on_publish(struct mosquitto *m, void *obj, int mid)
{
	(void)m;
	(void)obj;
	acked_mid = mid;
}

static void on_connect(struct mosquitto *m, void *obj, int rc)
{
	(void)m;
	(void)obj;
	connected = (rc == MOSQ_ERR_SUCCESS);
	set_ready(connected);
	if (!connected) fprintf(stderr, "MQTT CONNACK refused: %d\n", rc);
}

static void on_disconnect(struct mosquitto *m, void *obj, int rc)
{
	(void)m;
	(void)obj;
	connected = 0;
	set_ready(false);
	if (!quitting) fprintf(stderr, "MQTT disconnected: %d\n", rc);
}

static void on_signal(int sig)
{
	(void)sig;
	quitting = 1;
}

static int publish_file(const char *topic, int retain, const char *path)
{
	FILE *f;
	long len;
	char *buf;
	size_t n;
	int rc = -1;

	f = fopen(path, "rb");
	if (!f)
		return -1;

	if (fseek(f, 0, SEEK_END) != 0)
		goto out_close;
	len = ftell(f);
	if (len < 0 || len > MAX_PAYLOAD)
		goto out_close;
	rewind(f);

	buf = malloc(len ? (size_t)len : 1);
	if (!buf)
		goto out_close;

	n = fread(buf, 1, (size_t)len, f);
	if (n == (size_t)len && connected) {
		int mid = -1;
		acked_mid = -1;
		rc = mosquitto_publish(mosq, &mid, topic, (int)n, buf, 1, retain);
		if (rc == MOSQ_ERR_SUCCESS) {
			/* QoS 1: keep the file until the broker confirms PUBACK. */
			for (int i = 0; i < 40 && !quitting; i++) {
				rc = mosquitto_loop(mosq, 100, 1);
				if (rc != MOSQ_ERR_SUCCESS) {
					connected = 0;
					set_ready(false);
					break;
				}
				if (acked_mid == mid) break;
			}
			if (acked_mid != mid) rc = -1;
		}
	}
	free(buf);

out_close:
	fclose(f);
	return rc;
}

/* A rejected publish is retried after reconnect; never delete its payload. */
static int handle_line(const char *line)
{
	char copy[1024];
	char *save = NULL, *retain_s, *topic, *path;
	int rc;
	snprintf(copy, sizeof(copy), "%s", line);
	retain_s = strtok_r(copy, "\t\r\n", &save);
	topic = strtok_r(NULL, "\t\r\n", &save);
	path = strtok_r(NULL, "\t\r\n", &save);
	if (!retain_s || !topic || !path) return 1;
	rc = publish_file(topic, retain_s[0] == '1', path);
	if (rc == MOSQ_ERR_SUCCESS) {
		unlink(path);
		return 1;
	}
	fprintf(stderr, "MQTT publish failed: %s (%d); will retry\n", topic, rc);
	set_ready(false);
	connected = 0;
	return 0;
}

int main(int argc, char **argv)
{
	const char *host;
	const char *port_s;
	const char *client_prefix;
	const char *camera_id;
	const char *fifo;
	struct sigaction sa;
	char client_id[128];
	int port;
	int rc;
	FILE *fp;
	int fd;
	time_t retry_at = 0;
	char line[1024], pending[1024] = {0};

	/* Used by the web UI to validate a user-supplied CA (no private key). */
	if (argc == 3 && strcmp(argv[1], "--check-ca") == 0) {
		mbedtls_x509_crt chain, *c;
		int ok;
		mbedtls_x509_crt_init(&chain);
		ok = mbedtls_x509_crt_parse_file(&chain, argv[2]) == 0;
		for (c = &chain; c && c->raw.len; c = c->next)
			if (!c->ca_istrue) ok = 0;
		ok = ok && chain.raw.len > 0;
		mbedtls_x509_crt_free(&chain);
		return ok ? 0 : 1;
	}

	if (argc < 2) {
		fprintf(stderr, "Usage: %s FIFO\n", argv[0]);
		return 1;
	}
	fifo = argv[1];

	host = getenv("HA_MQTT_HOST");
	port_s = getenv("HA_MQTT_PORT");
	client_prefix = getenv("HA_MQTT_CLIENT_PREFIX");
	camera_id = getenv("HA_CAMERA_ID");

	if (!host || !*host) {
		fprintf(stderr, "ha-mqtt-pubd: HA_MQTT_HOST is not set\n");
		return 1;
	}
	port = port_s ? atoi(port_s) : 1883;

	snprintf(client_id, sizeof(client_id), "%s-pubd-%s",
		 client_prefix && *client_prefix ? client_prefix : "thingino-ha",
		 camera_id && *camera_id ? camera_id : "thingino");

	mosquitto_lib_init();

	mosq = mosquitto_new(client_id, true, NULL);
	if (!mosq)
		return 1;

	{
		const char *user = getenv("HA_MQTT_USER");
		const char *pass = getenv("HA_MQTT_PASS");
		if (user && *user)
			mosquitto_username_pw_set(mosq, user, pass);
	}

	if (getenv("HA_MQTT_SSL") &&
	    strcmp(getenv("HA_MQTT_SSL"), "true") == 0) {
		if (access("/etc/ha-mqtt-ca.pem", R_OK) == 0) {
			rc = mosquitto_tls_set(mosq, "/etc/ha-mqtt-ca.pem", NULL, NULL, NULL, NULL);
		} else {
			rc = mosquitto_int_option(mosq, MOSQ_OPT_TLS_USE_OS_CERTS, 1);
		}
		if (rc != MOSQ_ERR_SUCCESS) {
			fprintf(stderr, "MQTT TLS configuration failed: %s\n", mosquitto_strerror(rc));
			mosquitto_destroy(mosq);
			mosquitto_lib_cleanup();
			return 1;
		}
		if (getenv("HA_MQTT_TLS_SKIP_VERIFY") &&
		    strcmp(getenv("HA_MQTT_TLS_SKIP_VERIFY"), "true") == 0)
			mosquitto_tls_insecure_set(mosq, true);
	}

	mosquitto_connect_callback_set(mosq, on_connect);
	mosquitto_disconnect_callback_set(mosq, on_disconnect);
	mosquitto_publish_callback_set(mosq, on_publish);

	/* Avoid the threaded loop API: embedded libmosquitto may lack pthreads. */
	set_ready(false);
	rc = mosquitto_connect(mosq, host, port, KEEPALIVE_S);
	if (rc != MOSQ_ERR_SUCCESS)
		fprintf(stderr, "MQTT initial connect failed: %s\n", mosquitto_strerror(rc));
	retry_at = time(NULL) + 3;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	/*
	 * ha-daemon creates the FIFO before starting this daemon, but
	 * recreate it here too. If the node is ever missing, a shell writer
	 * using O_CREAT would silently create a regular file that nothing
	 * reads, so self-heal by re-creating the FIFO node first.
	 */
	if (mkfifo(fifo, 0600) != 0 && errno != EEXIST) {
		perror("MQTT FIFO mkfifo");
		return 1;
	}
	/* Linux FIFO O_RDWR keeps writers from blocking while idle. */
	fd = open(fifo, O_RDWR | O_NONBLOCK);
	if (fd < 0 || !(fp = fdopen(fd, "r"))) {
		perror("MQTT FIFO open");
		if (fd >= 0) close(fd);
		return 1;
	}

	while (!quitting) {
		if (mosquitto_socket(mosq) >= 0) {
			rc = mosquitto_loop(mosq, 100, 1);
			if (rc != MOSQ_ERR_SUCCESS) {
				connected = 0;
				set_ready(false);
			}
		} else {
			usleep(100000);
		}

		if (!connected) {
			if (time(NULL) >= retry_at) {
				rc = mosquitto_reconnect(mosq);
				retry_at = time(NULL) + 3;
				if (rc != MOSQ_ERR_SUCCESS)
					fprintf(stderr, "MQTT reconnect failed: %s\n", mosquitto_strerror(rc));
			}
			continue;
		}

		if (pending[0]) {
			if (!handle_line(pending)) continue;
			pending[0] = 0;
		}

		/* Nonblocking FIFO read; cap each burst to keep MQTT alive. */
		clearerr(fp);
		for (int i = 0; i < 32 && fgets(line, sizeof(line), fp); i++) {
			if (!handle_line(line)) {
				snprintf(pending, sizeof(pending), "%s", line);
				break;
			}
		}
	}

	set_ready(false);
	fclose(fp);
	mosquitto_disconnect(mosq);
	mosquitto_destroy(mosq);
	mosquitto_lib_cleanup();
	return 0;
}
