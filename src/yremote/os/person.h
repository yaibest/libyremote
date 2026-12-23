/* Whether the person whose session this process is in is there: files, terminals and forwarded ports are for a person
 * logged in with the screen unlocked, never a way around the system's own login (tools.md). */
#ifndef YR_OS_PERSON_H
#define YR_OS_PERSON_H

enum { YR_PERSON_NONE = 0,          /* nobody logged in here, or another user's session is at the screen */
       YR_PERSON_HERE = 1,
       YR_PERSON_LOCKED = 2 };      /* logged in, the screen locked */
int yr_person_state(void);
/* the lab's only (a test machine whose screen is locked): yr_person_state says HERE in this process from now on. No
 * program for people calls it */
void yr_person_test_here(void);

#endif
