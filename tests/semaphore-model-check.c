/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Exhaustive state-space model checker for the lock-free semaphore protocol
 * in src/libc/semaphore.c.
 *
 * Note on memory model: this checker explores all interleavings of individual
 * atomic operations under sequential consistency (SC).  It does not model
 * weak acquire/release memory reordering.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_THREADS	4
#define WAITERS_BIT	0x80U
#define COUNT_MASK	0x7fU
#define HASH_BUCKETS	(1U << 20)
#define HASH_MASK	(HASH_BUCKETS - 1U)
#define MAX_STATES	1500000U

/* Modes selecting the clean protocol, a mutant, or a bit-clearing proposal. */
enum model_mode {
	MODE_CLEAN = 0,
	MODE_MUT_READ_NEW_VAL,
	MODE_MUT_CLEAR_BIT_IN_POST,
	MODE_MUT_DROP_HANDOFF,
	MODE_PROP_NAIVE_CLEAR,
	MODE_PROP_CLEAR_WITH_WAKE_ALL
};

/* Operation assigned to each simulated thread. */
enum thread_op {
	OP_NONE = 0,
	OP_POST,
	OP_WAIT,
	OP_WAIT_TIMEOUT,
	OP_WAIT_FREE,
	OP_TRYWAIT
};

/* Program counter states (one atomic step per transition). */
enum thread_pc {
	PC_DONE = 0,
	/* sem_post steps */
	PC_POST_READ_META,
	PC_POST_CAS,
	PC_POST_CHECK_WAKE,
	/* sem_trywait steps */
	PC_TRYWAIT_CAS,
	/* sem_wait / sem_timedwait / wait+destroy+free steps */
	PC_WAIT_TRY,
	PC_WAIT_INC_WAITERS,
	PC_WAIT_SET_BIT,
	PC_WAIT_SLEEP,
	PC_WAIT_ASLEEP,
	PC_WAIT_HANDOFF_READ,
	PC_WAIT_HANDOFF_WAKE,
	PC_WAIT_DEC_WAITERS_RETRY,
	PC_WAIT_DEC_WAITERS_FAIL,
	PC_WAIT_CLEAR_TRY,
	PC_WAIT_CLEAR_WAKE_ALL,
	PC_WAIT_DESTROY_FREE
};

/* Compact per-thread state for BFS exploration. */
struct thread_state {
	uint8_t op;
	uint8_t pc;
	uint8_t saved_word;
	uint8_t can_timeout;
	uint8_t did_sleep;
};

/* Complete model state hashed into the visited table. */
struct model_state {
	uint8_t word;
	uint8_t waiters;
	uint8_t freed;
	uint8_t post_ok;
	uint8_t wait_ok;
	uint8_t nthreads;
	struct thread_state t[MAX_THREADS];
};

/* BFS queue node keeping parent link for shortest-counterexample traces. */
struct state_node {
	struct model_state s;
	int32_t parent;
	uint8_t actor;
	uint8_t action;
	uint32_t next_hash;
};

/* Action tags for printing counterexample traces. */
enum trace_action {
	ACT_INIT = 0,
	ACT_POST_META,
	ACT_POST_CAS,
	ACT_POST_WAKE,
	ACT_POST_NOWAKE,
	ACT_TRYWAIT_OK,
	ACT_TRYWAIT_EAGAIN,
	ACT_WAIT_TRY_OK,
	ACT_WAIT_TRY_EAGAIN,
	ACT_WAIT_INC_W,
	ACT_WAIT_SET_BIT_OK,
	ACT_WAIT_SET_BIT_RETRY,
	ACT_WAIT_SLEEP_PARK,
	ACT_WAIT_SLEEP_EAGAIN,
	ACT_WAIT_SLEEP_TIMEOUT,
	ACT_WAIT_HANDOFF_READ,
	ACT_WAIT_HANDOFF_WAKE,
	ACT_WAIT_DEC_W_RETRY,
	ACT_WAIT_DEC_W_FAIL,
	ACT_WAIT_DEC_W_OK,
	ACT_WAIT_CLEAR_CAS,
	ACT_WAIT_CLEAR_WAKE_ALL,
	ACT_WAIT_DESTROY_FREE
};

/* Global BFS storage (allocated once at startup). */
static struct state_node *nodes;
static uint32_t *buckets;
static uint32_t node_count;

/* Forward declarations. */
static uint32_t hash_state(const struct model_state *s);
static int enqueue_state(const struct model_state *s, int32_t parent, uint8_t actor, uint8_t action);
static const char *action_name(uint8_t action);
static void print_trace(int32_t index);
static void enqueue_wake_one(const struct model_state *base, int32_t parent, uint8_t actor, uint8_t action, enum model_mode mode);
static void wake_all_sleepers(struct model_state *ns);
static int check_terminal_invariants(const struct model_state *s, uint8_t init_count, int32_t idx, const char *label);
static int run_scenario(const char *label, enum model_mode mode, uint8_t init_count, uint8_t nthreads, const enum thread_op *ops, int expect_violation);
static int run_suite(enum model_mode mode, const char *mode_name, int expect_violation);

/* Computes a 32-bit FNV-1a hash of a model_state. */
static uint32_t
hash_state(
	const struct model_state *s)
{
	const uint8_t *bytes;
	uint32_t h;
	size_t i;

	bytes = (const uint8_t *)s;
	h = 2166136261U;
	for (i = 0; i < sizeof(*s); i++) {
		h ^= bytes[i];
		h *= 16777619U;
	}

	return h;
}

/* Inserts a state if unvisited; returns its index or -1 if already seen. */
static int
enqueue_state(
	const struct model_state *s,
	int32_t parent,
	uint8_t actor,
	uint8_t action)
{
	uint32_t h;
	uint32_t idx;

	h = hash_state(s) & HASH_MASK;
	for (idx = buckets[h]; idx != UINT32_MAX; idx = nodes[idx].next_hash) {
		if (memcmp(&nodes[idx].s, s, sizeof(*s)) == 0)
			return -1;
	}

	if (node_count >= MAX_STATES) {
		fprintf(stderr, "FATAL: state limit (%u) exceeded\n", MAX_STATES);
		exit(2);
	}

	idx = node_count++;
	nodes[idx].s = *s;
	nodes[idx].parent = parent;
	nodes[idx].actor = actor;
	nodes[idx].action = action;
	nodes[idx].next_hash = buckets[h];
	buckets[h] = idx;
	return (int)idx;
}

/* Returns a human-readable name for a trace action. */
static const char *
action_name(
	uint8_t action)
{
	switch (action) {
	case ACT_INIT: return "INIT";
	case ACT_POST_META: return "post:read_meta";
	case ACT_POST_CAS: return "post:cas_inc";
	case ACT_POST_WAKE: return "post:futex_wake";
	case ACT_POST_NOWAKE: return "post:no_wake";
	case ACT_TRYWAIT_OK: return "trywait:ok";
	case ACT_TRYWAIT_EAGAIN: return "trywait:EAGAIN";
	case ACT_WAIT_TRY_OK: return "wait:try_ok";
	case ACT_WAIT_TRY_EAGAIN: return "wait:try_EAGAIN";
	case ACT_WAIT_INC_W: return "wait:inc_waiters";
	case ACT_WAIT_SET_BIT_OK: return "wait:set_bit_ok";
	case ACT_WAIT_SET_BIT_RETRY: return "wait:set_bit_retry";
	case ACT_WAIT_SLEEP_PARK: return "wait:futex_park";
	case ACT_WAIT_SLEEP_EAGAIN: return "wait:futex_EAGAIN";
	case ACT_WAIT_SLEEP_TIMEOUT: return "wait:timeout_EINTR";
	case ACT_WAIT_HANDOFF_READ: return "wait:handoff_read";
	case ACT_WAIT_HANDOFF_WAKE: return "wait:handoff_wake";
	case ACT_WAIT_DEC_W_RETRY: return "wait:dec_waiters_retry";
	case ACT_WAIT_DEC_W_FAIL: return "wait:dec_waiters_fail";
	case ACT_WAIT_DEC_W_OK: return "wait:dec_waiters_ok";
	case ACT_WAIT_CLEAR_CAS: return "wait:clear_bit_cas";
	case ACT_WAIT_CLEAR_WAKE_ALL: return "wait:clear_wake_all";
	case ACT_WAIT_DESTROY_FREE: return "wait:destroy_free";
	default: return "?";
	}
}

/* Prints the shortest trace leading to state index. */
static void
print_trace(
	int32_t index)
{
	int32_t path[128];
	int depth;
	int i;

	depth = 0;
	while (index >= 0 && depth < 128) {
		path[depth++] = index;
		index = nodes[index].parent;
	}

	for (i = depth - 1; i >= 0; i--) {
		const struct state_node *n;

		n = &nodes[path[i]];
		printf("    step %2d: T%u %-22s -> word=0x%02x(bit=%u,cnt=%u) waiters=%u freed=%u post_ok=%u wait_ok=%u\n",
		       depth - 1 - i,
		       (unsigned)n->actor,
		       action_name(n->action),
		       (unsigned)n->s.word,
		       (unsigned)((n->s.word & WAITERS_BIT) != 0),
		       (unsigned)(n->s.word & COUNT_MASK),
		       (unsigned)n->s.waiters,
		       (unsigned)n->s.freed,
		       (unsigned)n->s.post_ok,
		       (unsigned)n->s.wait_ok);
	}
}

/* Non-deterministically wakes one sleeper (branching over every parked thread). */
static void
enqueue_wake_one(
	const struct model_state *base,
	int32_t parent,
	uint8_t actor,
	uint8_t action,
	enum model_mode mode)
{
	unsigned k;
	int any;

	any = 0;
	for (k = 0; k < base->nthreads; k++) {
		if (base->t[k].pc == PC_WAIT_ASLEEP) {
			struct model_state ns;

			any = 1;

			/* Normal wakeup: sleeper retries acquisition. */
			ns = *base;
			ns.t[k].pc = PC_WAIT_DEC_WAITERS_RETRY;
			(void)enqueue_state(&ns, parent, actor, action);

			/* Simultaneous timeout/EINTR: sleeper consumes the wake and exits. */
			if (base->t[k].can_timeout) {
				ns = *base;
				ns.t[k].can_timeout = 0;
				if (mode == MODE_MUT_DROP_HANDOFF)
					ns.t[k].pc = PC_WAIT_DEC_WAITERS_FAIL;
				else
					ns.t[k].pc = PC_WAIT_HANDOFF_READ;
				(void)enqueue_state(&ns, parent, actor, action);
			}
		}
	}

	/* If nobody is asleep, enqueue the wake with no sleeper transitioned. */
	if (!any)
		(void)enqueue_state(base, parent, actor, action);
}

/* Wakes every thread currently parked in PC_WAIT_ASLEEP. */
static void
wake_all_sleepers(
	struct model_state *ns)
{
	unsigned i;

	for (i = 0; i < ns->nthreads; i++) {
		if (ns->t[i].pc == PC_WAIT_ASLEEP)
			ns->t[i].pc = PC_WAIT_DEC_WAITERS_RETRY;
	}
}

/* Checks invariants (1) no lost wake and (2) exact count conservation at terminal states. */
static int
check_terminal_invariants(
	const struct model_state *s,
	uint8_t init_count,
	int32_t idx,
	const char *label)
{
	unsigned i;
	int any_asleep;
	unsigned rem;

	any_asleep = 0;
	for (i = 0; i < s->nthreads; i++) {
		if (s->t[i].pc == PC_WAIT_ASLEEP)
			any_asleep = 1;
	}

	rem = s->word & COUNT_MASK;

	/* Invariant 1: no thread left asleep when count > 0. */
	if (any_asleep && rem > 0U) {
		printf("  COUNTEREXAMPLE [%s]: INVARIANT 1 VIOLATED (sleeper stuck with count=%u)\n",
		       label, rem);
		print_trace(idx);
		return 1;
	}

	/* Invariant 2: exact count conservation when semaphore is still live. */
	if (!s->freed && (unsigned)init_count + (unsigned)s->post_ok != (unsigned)s->wait_ok + rem) {
		printf("  COUNTEREXAMPLE [%s]: INVARIANT 2 VIOLATED (init=%u + post=%u != wait=%u + rem=%u)\n",
		       label, (unsigned)init_count, (unsigned)s->post_ok,
		       (unsigned)s->wait_ok, rem);
		print_trace(idx);
		return 1;
	}

	return 0;
}

/* Exhaustively explores all atomic interleavings for one thread configuration. */
static int
run_scenario(
	const char *label,
	enum model_mode mode,
	uint8_t init_count,
	uint8_t nthreads,
	const enum thread_op *ops,
	int expect_violation)
{
	struct model_state init;
	uint32_t head;
	unsigned i;
	int violation;

	memset(buckets, 0xff, HASH_BUCKETS * sizeof(uint32_t));
	node_count = 0;

	memset(&init, 0, sizeof(init));
	init.word = init_count;
	init.nthreads = nthreads;

	for (i = 0; i < nthreads; i++) {
		init.t[i].op = (uint8_t)ops[i];
		if (ops[i] == OP_POST) {
			init.t[i].pc = PC_POST_READ_META;
		} else if (ops[i] == OP_TRYWAIT) {
			init.t[i].pc = PC_TRYWAIT_CAS;
		} else if (ops[i] == OP_WAIT || ops[i] == OP_WAIT_FREE) {
			init.t[i].pc = PC_WAIT_TRY;
		} else if (ops[i] == OP_WAIT_TIMEOUT) {
			init.t[i].pc = PC_WAIT_TRY;
			init.t[i].can_timeout = 1;
		}
	}

	(void)enqueue_state(&init, -1, 0, ACT_INIT);
	violation = 0;

	/* Standard BFS over all enabled single-thread atomic transitions. */
	for (head = 0; head < node_count && !violation; head++) {
		struct model_state cur;
		int any_enabled;

		cur = nodes[head].s;
		any_enabled = 0;

		for (i = 0; i < cur.nthreads && !violation; i++) {
			struct model_state ns;
			uint8_t pc;

			pc = cur.t[i].pc;
			if (pc == PC_DONE || pc == PC_WAIT_ASLEEP)
				continue;

			any_enabled = 1;
			ns = cur;

			switch (pc) {
			case PC_POST_READ_META:
				if (cur.freed) {
					printf("  COUNTEREXAMPLE [%s]: INVARIANT 3 VIOLATED (post read meta after free)\n", label);
					print_trace((int32_t)head);
					violation = 1;
					break;
				}
				ns.t[i].pc = PC_POST_CAS;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_POST_META);
				break;

			case PC_POST_CAS:
				if (cur.freed) {
					printf("  COUNTEREXAMPLE [%s]: INVARIANT 3 VIOLATED (post CAS after free)\n", label);
					print_trace((int32_t)head);
					violation = 1;
					break;
				}
				ns.t[i].saved_word = cur.word;
				if (mode == MODE_MUT_CLEAR_BIT_IN_POST) {
					ns.word = (uint8_t)((cur.word & COUNT_MASK) + 1U);
				} else {
					ns.word = (uint8_t)((cur.word & WAITERS_BIT) | ((cur.word & COUNT_MASK) + 1U));
				}
				ns.post_ok++;
				ns.t[i].pc = PC_POST_CHECK_WAKE;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_POST_CAS);
				break;

			case PC_POST_CHECK_WAKE:
				if (mode == MODE_MUT_READ_NEW_VAL) {
					/* Mutant: reads sem->value after CAS instead of saved old word. */
					if (cur.freed) {
						printf("  COUNTEREXAMPLE [%s]: INVARIANT 3 VIOLATED (post read sem->value after destroy+free)\n", label);
						print_trace((int32_t)head);
						violation = 1;
						break;
					}
					ns.t[i].pc = PC_DONE;
					if ((cur.word & WAITERS_BIT) != 0)
						enqueue_wake_one(&ns, (int32_t)head, (uint8_t)i, ACT_POST_WAKE, mode);
					else
						(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_POST_NOWAKE);
				} else {
					/* Clean: inspects only saved old word; futex_wake uses address only. */
					ns.t[i].pc = PC_DONE;
					if ((cur.t[i].saved_word & WAITERS_BIT) != 0)
						enqueue_wake_one(&ns, (int32_t)head, (uint8_t)i, ACT_POST_WAKE, mode);
					else
						(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_POST_NOWAKE);
				}
				break;

			case PC_TRYWAIT_CAS:
				ns.t[i].pc = PC_DONE;
				if ((cur.word & COUNT_MASK) != 0) {
					ns.word = (uint8_t)((cur.word & WAITERS_BIT) | ((cur.word & COUNT_MASK) - 1U));
					ns.wait_ok++;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_TRYWAIT_OK);
				} else {
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_TRYWAIT_EAGAIN);
				}
				break;

			case PC_WAIT_TRY:
				if ((cur.word & COUNT_MASK) != 0) {
					ns.word = (uint8_t)((cur.word & WAITERS_BIT) | ((cur.word & COUNT_MASK) - 1U));
					ns.wait_ok++;
					if (cur.t[i].did_sleep && mode == MODE_PROP_NAIVE_CLEAR && cur.waiters == 0) {
						/* Proposal A (naive): after acquiring, if waiters==0, clear bit 31. */
						ns.t[i].pc = PC_WAIT_CLEAR_TRY;
					} else if (cur.t[i].did_sleep && mode == MODE_PROP_CLEAR_WITH_WAKE_ALL) {
						/* Proposal B: still holds waiters ref; if waiters==1, clear + wake_all, then dec. */
						if (cur.waiters == 1)
							ns.t[i].pc = PC_WAIT_CLEAR_TRY;
						else {
							ns.waiters--;
							ns.t[i].pc = (cur.t[i].op == OP_WAIT_FREE) ? PC_WAIT_DESTROY_FREE : PC_DONE;
						}
					} else if (cur.t[i].op == OP_WAIT_FREE) {
						ns.t[i].pc = PC_WAIT_DESTROY_FREE;
					} else {
						ns.t[i].pc = PC_DONE;
					}
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_TRY_OK);
				} else {
					if (cur.t[i].did_sleep && mode == MODE_PROP_CLEAR_WITH_WAKE_ALL) {
						/* Already holds waiters ref from previous sleep; go straight to set_bit. */
						ns.t[i].pc = PC_WAIT_SET_BIT;
					} else {
						ns.t[i].pc = PC_WAIT_INC_WAITERS;
					}
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_TRY_EAGAIN);
				}
				break;

			case PC_WAIT_INC_WAITERS:
				ns.waiters++;
				ns.t[i].did_sleep = 1;
				ns.t[i].pc = PC_WAIT_SET_BIT;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_INC_W);
				break;

			case PC_WAIT_SET_BIT:
				if (cur.word == 0) {
					ns.word = WAITERS_BIT;
					ns.t[i].pc = PC_WAIT_SLEEP;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_SET_BIT_OK);
				} else if (cur.word == WAITERS_BIT) {
					ns.t[i].pc = PC_WAIT_SLEEP;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_SET_BIT_OK);
				} else {
					ns.t[i].pc = PC_WAIT_DEC_WAITERS_RETRY;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_SET_BIT_RETRY);
				}
				break;

			case PC_WAIT_SLEEP:
				/* Branch 1: normal futex_wait comparison against WAITERS_BIT. */
				if (cur.word == WAITERS_BIT) {
					ns.t[i].pc = PC_WAIT_ASLEEP;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_SLEEP_PARK);
				} else {
					ns.t[i].pc = PC_WAIT_DEC_WAITERS_RETRY;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_SLEEP_EAGAIN);
				}

				/* Branch 2: timeout/EINTR (only for OP_WAIT_TIMEOUT threads). */
				if (cur.t[i].can_timeout) {
					ns = cur;
					ns.t[i].can_timeout = 0;
					if (mode == MODE_MUT_DROP_HANDOFF)
						ns.t[i].pc = PC_WAIT_DEC_WAITERS_FAIL;
					else
						ns.t[i].pc = PC_WAIT_HANDOFF_READ;
					(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_SLEEP_TIMEOUT);
				}
				break;

			case PC_WAIT_HANDOFF_READ:
				ns.t[i].saved_word = cur.word;
				if ((cur.word & COUNT_MASK) != 0)
					ns.t[i].pc = PC_WAIT_HANDOFF_WAKE;
				else
					ns.t[i].pc = PC_WAIT_DEC_WAITERS_FAIL;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_HANDOFF_READ);
				break;

			case PC_WAIT_HANDOFF_WAKE:
				ns.t[i].pc = PC_WAIT_DEC_WAITERS_FAIL;
				enqueue_wake_one(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_HANDOFF_WAKE, mode);
				break;

			case PC_WAIT_DEC_WAITERS_RETRY:
				if (mode == MODE_PROP_CLEAR_WITH_WAKE_ALL) {
					/* Keeps waiters ref across retry until acquisition succeeds or wait fails. */
					ns.t[i].pc = PC_WAIT_TRY;
				} else {
					ns.waiters--;
					ns.t[i].pc = PC_WAIT_TRY;
				}
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_DEC_W_RETRY);
				break;

			case PC_WAIT_CLEAR_TRY:
				if ((cur.word & WAITERS_BIT) != 0) {
					ns.word = (uint8_t)(cur.word & COUNT_MASK);
					if (mode == MODE_PROP_CLEAR_WITH_WAKE_ALL) {
						ns.t[i].pc = PC_WAIT_CLEAR_WAKE_ALL;
					} else {
						ns.t[i].pc = (cur.t[i].op == OP_WAIT_FREE) ? PC_WAIT_DESTROY_FREE : PC_DONE;
					}
				} else {
					if (mode == MODE_PROP_CLEAR_WITH_WAKE_ALL)
						ns.waiters--;
					ns.t[i].pc = (cur.t[i].op == OP_WAIT_FREE) ? PC_WAIT_DESTROY_FREE : PC_DONE;
				}
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_CLEAR_CAS);
				break;

			case PC_WAIT_CLEAR_WAKE_ALL:
				wake_all_sleepers(&ns);
				ns.waiters--;
				ns.t[i].pc = (cur.t[i].op == OP_WAIT_FREE) ? PC_WAIT_DESTROY_FREE : PC_DONE;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_CLEAR_WAKE_ALL);
				break;

			case PC_WAIT_DEC_WAITERS_FAIL:
				ns.waiters--;
				ns.t[i].pc = PC_DONE;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_DEC_W_FAIL);
				break;

			case PC_WAIT_DESTROY_FREE:
				/* Only succeeds if waiters == 0 (otherwise EBUSY, not freed). */
				if (cur.waiters == 0)
					ns.freed = 1;
				ns.t[i].pc = PC_DONE;
				(void)enqueue_state(&ns, (int32_t)head, (uint8_t)i, ACT_WAIT_DESTROY_FREE);
				break;

			default:
				break;
			}
		}

		if (!any_enabled && !violation)
			violation = check_terminal_invariants(&cur, init_count, (int32_t)head, label);
	}

	if (expect_violation) {
		if (violation) {
			printf("  %-32s: KILLED as expected (%u states explored)\n", label, node_count);
			return 0;
		}
		return 1;
	}

	if (violation) {
		printf("  %-32s: FAIL (%u states explored)\n", label, node_count);
		return 1;
	}

	printf("  %-32s: PASS (%u states explored)\n", label, node_count);
	return 0;
}

/* Runs the full scenario matrix for one protocol mode. */
static int
run_suite(
	enum model_mode mode,
	const char *mode_name,
	int expect_violation)
{
	int failures;
	int any_killed;
	const enum thread_op s1[] = { OP_POST, OP_WAIT_FREE };
	const enum thread_op s2[] = { OP_POST, OP_POST, OP_WAIT, OP_WAIT };
	const enum thread_op s3[] = { OP_POST, OP_WAIT, OP_WAIT_TIMEOUT };
	const enum thread_op s4[] = { OP_POST, OP_WAIT, OP_TRYWAIT };
	const enum thread_op s5[] = { OP_POST, OP_POST, OP_WAIT, OP_WAIT_TIMEOUT };

	printf("=== %s ===\n", mode_name);
	failures = 0;
	any_killed = 0;

	/* Scenario 1: 1 post + 1 wait-then-destroy+free (init count 0). */
	if (run_scenario("1P+1W_free(c=0)", mode, 0, 2, s1, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	/* Scenario 2: 2 posts + 2 waits across initial counts 0, 1, 2. */
	if (run_scenario("2P+2W(c=0)", mode, 0, 4, s2, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	if (run_scenario("2P+2W(c=1)", mode, 1, 4, s2, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	if (run_scenario("2P+2W(c=2)", mode, 2, 4, s2, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	/* Scenario 3: 1 post + 1 wait + 1 wait-with-timeout (handoff). */
	if (run_scenario("1P+1W+1WT(c=0)", mode, 0, 3, s3, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	/* Scenario 4: 1 post + 1 wait + 1 trywait (counts 0 and 1). */
	if (run_scenario("1P+1W+1TW(c=0)", mode, 0, 3, s4, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	if (run_scenario("1P+1W+1TW(c=1)", mode, 1, 3, s4, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	/* Scenario 5: 2 posts + 1 wait + 1 wait-with-timeout (4 threads, c=0). */
	if (run_scenario("2P+1W+1WT(c=0)", mode, 0, 4, s5, expect_violation) == 0) {
		if (expect_violation)
			any_killed = 1;
	} else if (!expect_violation) {
		failures++;
	}

	if (expect_violation) {
		if (!any_killed) {
			printf("  FAIL: mutant %s SURVIVED all scenarios\n", mode_name);
			return 1;
		}
		return 0;
	}

	return failures;
}

/*
 * Runs the clean model check, 3 mutation checks, and 2 sticky-bit clearing analyses.
 */
int
main(
	void)
{
	int failures;

	nodes = (struct state_node *)malloc(MAX_STATES * sizeof(*nodes));
	buckets = (uint32_t *)malloc(HASH_BUCKETS * sizeof(*buckets));
	if (nodes == NULL || buckets == NULL) {
		fprintf(stderr, "out of memory\n");
		return 2;
	}

	failures = 0;

	/* 1. Clean production protocol (sticky waiter bit): must PASS all scenarios. */
	failures += run_suite(MODE_CLEAN, "CLEAN (sticky waiter bit)", 0);

	/* 2. Three mandatory model mutations: each must emit a counterexample. */
	failures += run_suite(MODE_MUT_READ_NEW_VAL, "MUTANT 1 (read new val after CAS)", 1);
	failures += run_suite(MODE_MUT_CLEAR_BIT_IN_POST, "MUTANT 2 (clear waiter bit in post)", 1);
	failures += run_suite(MODE_MUT_DROP_HANDOFF, "MUTANT 3 (drop wake handoff)", 1);

	/* 3. Analysis of sticky-bit clearing proposals. */
	failures += run_suite(MODE_PROP_NAIVE_CLEAR, "ANALYSIS A (naive clear when waiters==0 -> expect counterexample)", 1);
	failures += run_suite(MODE_PROP_CLEAR_WITH_WAKE_ALL, "ANALYSIS B (clear while waiters==1 + futex_wake_all -> expect PASS)", 0);

	free(nodes);
	free(buckets);

	if (failures != 0) {
		printf("semaphore-model-check: FAIL (%d)\n", failures);
		return 1;
	}

	printf("semaphore-model-check: PASS\n");
	return 0;
}
