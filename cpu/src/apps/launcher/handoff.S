@ Same code that replaces hacktribe with a program, to replace the launcher.
@ It is copied in front of the program before it runs.

#define start handoff_start
#define program handoff_end

        .global handoff_end

#include "../../../launcher/launcher.S"
