/**
 * Copyright (c) 2026 Nemirtingas
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include "juice/juice.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static void sleep_ms(unsigned int ms) { Sleep(ms); }
static void yield(void) { SwitchToThread(); }
static uint64_t wall_ns(void) {
	LARGE_INTEGER frequency, counter;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&counter);
	return (uint64_t)((double)counter.QuadPart * 1e9 / (double)frequency.QuadPart);
}
static uint64_t thread_cpu_ns(void) {
	FILETIME creation, exit_time, kernel, user;
	GetThreadTimes(GetCurrentThread(), &creation, &exit_time, &kernel, &user);
	uint64_t kernel_100ns = ((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
	uint64_t user_100ns = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
	return (kernel_100ns + user_100ns) * 100;
}
static CRITICAL_SECTION received_lock;
static void lock_init(void) { InitializeCriticalSection(&received_lock); }
static void lock(void) { EnterCriticalSection(&received_lock); }
static void unlock(void) { LeaveCriticalSection(&received_lock); }
#else
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
static void sleep_ms(unsigned int ms) { usleep(ms * 1000); }
static void yield(void) { sched_yield(); }
static uint64_t clock_ns(clockid_t clock) {
	struct timespec ts;
	clock_gettime(clock, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint64_t wall_ns(void) { return clock_ns(CLOCK_MONOTONIC); }
static uint64_t thread_cpu_ns(void) { return clock_ns(CLOCK_THREAD_CPUTIME_ID); }
static pthread_mutex_t received_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_init(void) {}
static void lock(void) { pthread_mutex_lock(&received_lock); }
static void unlock(void) { pthread_mutex_unlock(&received_lock); }
#endif

#ifdef NO_BATCH_API
typedef struct juice_datagram {
	const char *data;
	size_t size;
	int ds;
} juice_datagram_t;
#endif

enum {
	RUN_DURATION_MS = 2000,
	DRAIN_DURATION_MS = 300,
	REPETITIONS = 5,
	BATCH_SIZE = 32,
	MAX_DATAGRAM_SIZE = 1200,
};

static const size_t datagram_sizes[] = {200, 1200};

typedef enum send_api { SEND_API_SINGLE, SEND_API_BATCH } send_api_t;

typedef struct measure {
	double datagrams_per_second;
	double cpu_ns_per_datagram;
	double delivered_ratio;
} measure_t;

static juice_agent_t *sender;
static juice_agent_t *receiver;
static size_t received_count;

static void on_candidate(juice_agent_t *agent, const char *sdp, void *user_ptr) {
	(void)user_ptr;
	juice_add_remote_candidate(agent == sender ? receiver : sender, sdp);
}

static void on_gathering_done(juice_agent_t *agent, void *user_ptr) {
	(void)user_ptr;
	juice_set_remote_gathering_done(agent == sender ? receiver : sender);
}

static void on_recv(juice_agent_t *agent, const char *data, size_t size, void *user_ptr) {
	(void)agent;
	(void)data;
	(void)size;
	(void)user_ptr;
	lock();
	++received_count;
	unlock();
}

static bool connect_agents(void) {
	juice_config_t config;
	memset(&config, 0, sizeof(config));
	config.concurrency_mode = JUICE_CONCURRENCY_MODE_POLL;
	config.cb_candidate = on_candidate;
	config.cb_gathering_done = on_gathering_done;
	sender = juice_create(&config);
	config.cb_recv = on_recv;
	receiver = juice_create(&config);
	if (!sender || !receiver)
		return false;

	char sdp[JUICE_MAX_SDP_STRING_LEN];
	juice_get_local_description(sender, sdp, JUICE_MAX_SDP_STRING_LEN);
	juice_set_remote_description(receiver, sdp);
	juice_get_local_description(receiver, sdp, JUICE_MAX_SDP_STRING_LEN);
	juice_set_remote_description(sender, sdp);
	juice_gather_candidates(sender);
	juice_gather_candidates(receiver);

	for (int t = 0; t < 15000; t += 100) {
		if (juice_get_state(sender) == JUICE_STATE_COMPLETED &&
		    juice_get_state(receiver) == JUICE_STATE_COMPLETED)
			return true;
		sleep_ms(100);
	}
	return false;
}

static size_t send_datagrams(send_api_t api, const juice_datagram_t *datagrams) {
	if (api == SEND_API_SINGLE) {
		size_t sent = 0;
		for (size_t i = 0; i < BATCH_SIZE; ++i) {
			if (juice_send(sender, datagrams[i].data, datagrams[i].size) == JUICE_ERR_SUCCESS)
				++sent;
			else
				yield();
		}
		return sent;
	}

#ifdef NO_BATCH_API
	return 0;
#else
	int ret = juice_send_batch(sender, datagrams, BATCH_SIZE);
	if (ret > 0)
		return (size_t)ret;

	yield();
	return 0;
#endif
}

static measure_t run(send_api_t api, size_t size) {
	static char payload[BATCH_SIZE][MAX_DATAGRAM_SIZE];
	juice_datagram_t datagrams[BATCH_SIZE];
	for (size_t i = 0; i < BATCH_SIZE; ++i) {
		memset(payload[i], (int)i, size);
		datagrams[i].data = payload[i];
		datagrams[i].size = size;
		datagrams[i].ds = 0;
	}

	lock();
	received_count = 0;
	unlock();

	size_t sent = 0;
	uint64_t wall_start = wall_ns();
	uint64_t cpu_start = thread_cpu_ns();
	uint64_t wall_end = wall_start + (uint64_t)RUN_DURATION_MS * 1000000ull;
	uint64_t now;
	while ((now = wall_ns()) < wall_end)
		sent += send_datagrams(api, datagrams);

	uint64_t cpu_elapsed = thread_cpu_ns() - cpu_start;
	uint64_t wall_elapsed = now - wall_start;

	sleep_ms(DRAIN_DURATION_MS);
	lock();
	size_t received = received_count;
	unlock();

	measure_t measure;
	measure.datagrams_per_second = sent ? (double)sent * 1e9 / (double)wall_elapsed : 0;
	measure.cpu_ns_per_datagram = sent ? (double)cpu_elapsed / (double)sent : 0;
	measure.delivered_ratio = sent ? (double)received / (double)sent : 0;
	return measure;
}

static int compare_doubles(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static double median(double *values, size_t count) {
	qsort(values, count, sizeof(double), compare_doubles);
	return values[count / 2];
}

static void print_row(const char *label, const char *api_name, size_t size, measure_t *measures) {
	double rates[REPETITIONS], cpus[REPETITIONS], delivered[REPETITIONS];
	for (size_t i = 0; i < REPETITIONS; ++i) {
		rates[i] = measures[i].datagrams_per_second;
		cpus[i] = measures[i].cpu_ns_per_datagram;
		delivered[i] = measures[i].delivered_ratio;
	}
	double rate = median(rates, REPETITIONS);
	printf("| %s | %s | %d | %.0f | %.0f | %.0f | %.1f %% |\n", label, api_name, (int)size,
	       rate / 1000.0, rate * (double)size * 8.0 / 1e6, median(cpus, REPETITIONS),
	       median(delivered, REPETITIONS) * 100.0);
	fflush(stdout);
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "Usage: %s <label>\n", argv[0]);
		return 1;
	}
	const char *label = argv[1];

	juice_set_log_level(JUICE_LOG_LEVEL_NONE);
	lock_init();
	if (!connect_agents()) {
		fprintf(stderr, "Connection failed\n");
		return 1;
	}

#ifdef NO_BATCH_API
	const send_api_t apis[] = {SEND_API_SINGLE};
#else
	const send_api_t apis[] = {SEND_API_SINGLE, SEND_API_BATCH};
#endif
	const size_t api_count = sizeof(apis) / sizeof(apis[0]);
	const char *api_names[] = {"juice_send", "juice_send_batch"};

	for (size_t s = 0; s < sizeof(datagram_sizes) / sizeof(datagram_sizes[0]); ++s) {
		measure_t measures[2][REPETITIONS];
		for (size_t r = 0; r < REPETITIONS; ++r)
			for (size_t a = 0; a < api_count; ++a)
				measures[a][r] = run(apis[a], datagram_sizes[s]);

		for (size_t a = 0; a < api_count; ++a)
			print_row(label, api_names[apis[a]], datagram_sizes[s], measures[a]);
	}

	juice_destroy(sender);
	juice_destroy(receiver);
	return 0;
}
