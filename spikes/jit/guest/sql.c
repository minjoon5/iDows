// SPDX-License-Identifier: GPL-3.0-or-later

// SQLite, which iOS leans on everywhere, as a real program: `sql` builds, indexes and
// queries a database in memory. `sql once` opens one and runs a few statements a single
// time, so that nearly all its time goes into code that has not run before.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sqlite3.h"

static unsigned long long sum;
static int row(void* u, int n, char** v, char** c) {
  (void)u, (void)c;
  for (int i = 0; i < n; i++) for (char* p = v[i] ? v[i] : ""; *p; p++) sum = (sum ^ (unsigned char)*p) * 1099511628211ull;
  return 0;
}
static void run(sqlite3* db, const char* q) {
  char* e = 0;
  if (sqlite3_exec(db, q, row, 0, &e)) fprintf(stderr, "%s: %s\n", q, e), exit(1);
}
static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

int main(int argc, char** argv) {
  const int rows = argc > 1 && !strcmp(argv[1], "once") ? 20 : 100000;
  double a = now();
  sqlite3* db;
  if (sqlite3_open(":memory:", &db)) return 1;
  char q[256];
  run(db, "create table t(id integer primary key, name text, v real, grp int)");
  snprintf(q, sizeof q, "with recursive c(x) as (select 1 union all select x+1 from c where x<%d) "
           "insert into t select x, printf('name-%%05d', (x*7919)%%100003), x*0.37, x%%97 from c", rows);
  run(db, q);
  run(db, "create index tn on t(name)");
  run(db, "select grp, count(*), sum(v), max(name) from t group by grp order by 3 desc");
  run(db, "select a.id, b.name from t a join t b on b.name = printf('name-%05d', a.id) where a.id % 5 = 0 order by b.name limit 500");
  run(db, "update t set v = v * 2 where name like '%77%'");
  run(db, "delete from t where grp in (select grp from t group by grp having count(*) % 2 = 0)");
  run(db, "select count(*), total(v) from t");
  sqlite3_close(db);
  printf("sqlite     %9.3f %016llx\n", now() - a, sum);
  return 0;
}
