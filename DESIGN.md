# Terminator — System Design & Architecture Document

This document provides a comprehensive breakdown of the design, system architecture, data structures, and POSIX system call interactions implemented in **Terminator**.

---

## 1. X11 GUI and Event Loop

### 1.1 Architecture & Primitives
Terminator's graphical interface is built directly with **Xlib (X11)** without high-level toolkit dependencies (GTK, Qt). The GUI is responsible for window rendering, tab headers, terminal scrolling, character input translation, and inter-process communication with tab shells.

Core Xlib primitives used:
- `XOpenDisplay()`, `XCreateSimpleWindow()`, `XMapWindow()`: Window creation and mapping.
- `XCreateGC()`, `XSetForeground()`, `XSetBackground()`: Graphics context and color state management.
- `XLoadQueryFont()`, `XTextWidth()`, `XDrawString()`: Monospace font metrics and text layout.
- `XCreatePixmap()`, `XCopyArea()`: Double buffering to eliminate flickering.
- `XLookupString()`: Translating raw X11 `KeyPress` events into ASCII/UTF-8 character buffers and `KeySym` values.
- `XSetSelectionOwner()`, `XChangeProperty()`, `XSendEvent()`: Interacting with the X11 selection clipboard (`XA_PRIMARY`, `CLIPBOARD`).

### 1.2 Non-Blocking Event Loop
To prevent busy-waiting, Terminator unifies event handling and IPC pipe reading into a single POSIX `poll()` multiplexing loop:

```
                  +---------------------------+
                  |   X11 Server Connection   |
                  |  (ConnectionNumber(dpy))  |
                  +-------------+-------------+
                                |
                                v
              +------------------------------------+
              |      POSIX poll() Multiplexer     |
              | (Monitors X11 fd + Tab output fds) |
              +-----------------+------------------+
                                |
            +-------------------+-------------------+
            |                                       |
    [X11 Events Ready]                     [Tab Output Ready]
            |                                       |
  XNextEvent() loop:                        Non-blocking read():
  - KeyPress                                - Append to scrollback
  - ButtonPress (Tabs/Scroll)               - Refresh command completion
  - Expose / ConfigureNotify                - Flag need_redraw = 1
            |                                       |
            +-------------------+-------------------+
                                |
                                v
                   [Flip Double Buffer Pixmap]
```

1. **X11 Event Drain**: All queued X11 events are drained via `while (XPending(dpy)) { XNextEvent(dpy, &ev); }`.
2. **File Descriptor Set Assembly**: The poll array contains:
   - `ConnectionNumber(dpy)` (the X11 socket).
   - Each active tab's output pipe read descriptor (`tab->from_tab_pipe[0]`).
3. **Timed Blocking**: `poll()` sleeps until either:
   - An X11 user action occurs (keystroke, mouse click, window resize).
   - Command output arrives from any tab.
   - A short timeout expires (20 ms) to ensure UI responsiveness.
4. **Double-Buffered Redraw**: If any data was received or state modified, all graphics operations are drawn to an off-screen `Pixmap` backbuffer and copied to the window via a single `XCopyArea()` call.

---

## 2. Thread Mode vs. Process Mode & Shared State Synchronization

Terminator supports two distinct execution models selected via command-line arguments:
- Default: Thread Mode (`./terminator`)
- Flag: Process Mode (`./terminator useProcess=True`)

### 2.1 Comparison Table

| Property | Thread Mode (`./terminator`) | Process Mode (`useProcess=True`) |
| :--- | :--- | :--- |
| **Tab Execution** | POSIX Thread (`pthread_create`) | Forked Child Process (`fork`) |
| **Address Space** | Shared address space | Separate, isolated virtual memory |
| **Directory State** | Per-tab `tab->cwd` buffer; child processes call `chdir(tab->cwd)` | Per-tab path buffer synchronized with the GUI after execution |
| **Tab Crash Impact** | Protected by process boundaries during command execution | Fully isolated; process crash reaped via `waitpid` |
| **GUI Communication** | Local socket and pipes | Local socket and pipes |
| **History Storage** | In-process memory + file | Anonymous Shared Memory (`mmap`) + file |
| **History Locking** | POSIX Named Semaphore | POSIX Named Semaphore (`sem_open`) |

### 2.2 Working Directory Isolation
A common design pitfall in multi-threaded shells is that `chdir()` modifies the current working directory for the entire process, which would cause `cd` in one tab to alter the working directory of all tabs.

**Terminator's Solution**:
- Every tab maintains its own isolated working directory path string `char cwd[PATH_MAX]`.
- When a user issues `cd <path>` in Tab $A$, only Tab $A$'s `cwd` buffer is updated.
- When an external command is executed via `fork() + execvp()`, the child process invokes `chdir(tab->cwd)` immediately after `fork()` and before `execvp()`.
- Built-ins like filename autocompletion and script file resolution explicitly resolve paths relative to `tab->cwd`.
- This guarantees 100% directory isolation between tabs in both Thread Mode and Process Mode.

### 2.3 Shared State Synchronization
The command history (up to 10,000 commands) is shared across all tabs and persisted to `~/.terminator_history`.

1. **Shared Memory (`mmap`)**:
   In Process Mode, memory is allocated prior to forking any tabs using:
   ```c
   mmap(NULL, sizeof(SharedHistory), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
   ```
   Because `MAP_SHARED` is inherited across `fork()`, all tab child processes read and write to the exact same physical memory pages.

2. **POSIX Semaphore Locking (`sem_open`)**:
   To prevent race conditions during concurrent command submissions across tabs, synchronization is enforced using a named POSIX semaphore:
   ```c
   sem_t *sem = sem_open(sem_name, O_CREAT | O_EXCL, 0600, 1);
   ```
   History reads and mutations take the same lock. Readers copy an entry into caller-owned memory before releasing it, so a concurrent full-history shift cannot invalidate a returned pointer. Updates perform:
   ```c
   sem_wait(sem);
   /* Update in-memory history table */
   /* Append entry to ~/.terminator_history */
   sem_post(sem);
   ```
   This guarantees atomicity across both processes and threads on Linux and macOS.

---

## 3. Process and Job Management

### 3.1 Foreground vs. Background Execution
Command execution always takes place in child processes created via `fork()`:

- **Foreground Commands**:
  1. The child process creates a new process group via `setpgid(0, 0)`.
  2. The parent shell sets the foreground process group in the tab's shared control block (`tab->control->fg_pid`).
  3. The shell blocks using `waitpid(-pgid, &status, WUNTRACED)`.
  4. If interrupted by `Ctrl+C` or `Ctrl+Z`, signals are routed to this process group.

- **Background Commands (`cmd &`)**:
  1. The child is placed in its own process group via `setpgid(0, 0)`.
  2. The shell creates a `Job` record with state `JOB_RUNNING`.
  3. The shell prints `[<job_id>] <pid>` and immediately returns the prompt without waiting.

### 3.2 Job Control Data Structures
Each tab keeps a linked list of jobs. A job tracks its process group ID, the PID and state of each pipeline stage, and the last stage’s exit status. The worker reaps background children while it waits for input. A pipeline finishes when every stage has exited and stops when its remaining stages have suspended.

### 3.3 Built-ins: `jobs`, `fg`, and `bg`
- **`jobs`**: Iterates through the list of jobs, calling `waitpid(-job->pgid, &status, WNOHANG | WUNTRACED | WCONTINUED)` to harvest state transitions, and prints status formatted as `[1]+ Stopped sleep 100`.
- **`fg [%id]`**: Retrieves the specified job (or current `+` job), sends `kill(-job->pgid, SIGCONT)`, stores the process group in `tab->control->fg_pid`, and waits for it via `waitpid()`.
- **`bg [%id]`**: Retrieves the stopped job, sends `kill(-job->pgid, SIGCONT)`, updates state to `JOB_RUNNING`, and prints `[<id>]+ <cmd> &`.

---

## 4. IPC (Pipes, `dup2`, Redirection & Substitutions)

### 4.1 GUI to Tab IPC
The GUI publishes a command in shared memory and sends a wake message over the tab’s Unix domain socket. The message carries a fresh standard input pipe descriptor via `SCM_RIGHTS`. The GUI closes its write end for Ctrl+D. The worker and its child processes send output via the tab’s separate output pipe.

After execution, the worker publishes its working directory and clears the atomic busy flag. The GUI observes that change before reading the directory snapshot. This lets output carry arbitrary text without reserving a completion marker.

### 4.2 Pipeline Implementation (`cmd1 | cmd2 | ... | cmdN`)
For a pipeline with $N$ commands:
1. A command line is split into $N$ stages, then heap storage is allocated for $N - 1$ pipes and $N$ child process IDs. There is no fixed pipeline-stage array limit; actual limits are the command buffer, available memory, and operating-system resources.
2. $N$ child processes are forked.
3. For child $i \in [0, N-1]$:
   - If $i > 0$: `dup2(pipes[i - 1][0], STDIN_FILENO)` (connects input from previous pipe).
   - If $i < N - 1$: `dup2(pipes[i][1], STDOUT_FILENO)` (connects output to next pipe).
   - If $i == N - 1$: Output redirects to `out_fd` (`from_tab_pipe[1]`).
   - All unused pipe file descriptors are closed in both child and parent.
   - All children join the lead child's process group `setpgid(pid, pgid)`.
4. Parent shell closes all pipeline descriptors and calls `waitpid()` for all children.

### 4.3 I/O Redirection (`<`, `>`, `>>`)
Redirection is performed inside each child process prior to `execvp()`:
- `< infile`: `open(infile, O_RDONLY)` followed by `dup2(fd, STDIN_FILENO)`. If the file does not exist, an error is written to standard error and the child calls `_exit(1)` without running the binary.
- `> outfile`: `open(outfile, O_WRONLY | O_CREAT | O_TRUNC, 0666)` followed by `dup2(fd, STDOUT_FILENO)`.
- `>> outfile`: `open(outfile, O_WRONLY | O_CREAT | O_APPEND, 0666)` followed by `dup2(fd, STDOUT_FILENO)`.
- Independent offsets: Because every command opens files independently, concurrent background commands reading the same file maintain distinct kernel file table entries (`struct file`) and independent seek offsets.

### 4.4 Command Substitutions (`$(...)` and backticks)
The shell scans for matching delimiters, tracking quotes and nested substitutions. It executes the substitution in a child shell, captures standard output through a pipe, and removes trailing newlines. Diagnostics go to the tab. The captured value is inserted as data while preserving the outer command’s quoting.

---

## 5. Data Structures for History & Autocompletion

### 5.1 Searchable History & Longest Common Substring (LCS)
The shared history maintains a table of up to 10,000 entries.

When `Ctrl+R` is pressed, the user enters a search term:
1. **Exact Match**: The history is scanned backward from index $N-1$ down to 0. If `strcmp(entry, term) == 0`, the most recent exact match is returned immediately.
2. **Longest Common Substring (LCS)**:
   If no exact match exists, Terminator computes the length of the longest common substring between the search term $S$ (length $M$) and each command $C$ (length $L$).
   - A sliding window tests substrings of $S$ from length $M$ down to 1 against $C$ using `strstr()`.
   - The global maximum LCS length $L_{\max}$ across all history entries is recorded.
   - If $L_{\max} > 2$, all commands sharing this maximum LCS length are returned in reverse chronological order.
   - If $L_{\max} \le 2$, `No match for search term in history` is printed.

### 5.2 Autocompletion & Longest Common Prefix (LCP)
When `Tab` is pressed:
1. The token preceding the cursor is extracted. If it contains a slash `/`, it is separated into directory path and file prefix; otherwise, the directory defaults to `tab->cwd`.
2. The directory is scanned using `opendir()` and `readdir()`.
3. All entries starting with the prefix are collected into `matches[]` and sorted alphabetically.
4. **Resolution Strategy**:
   - `count == 0`: No action.
   - `count == 1`: Word completed immediately. Directories append `/`; regular files append ` `.
   - `count > 1`: Computes Longest Common Prefix (LCP) across all matches:
     ```c
     void compute_lcp(char matches[][256], int count, char *lcp_out);
     ```
     - If the LCP is strictly longer than the current prefix, the line buffer expands to the LCP.
     - If the LCP cannot resolve the ambiguity, Terminator displays a numbered list:
       `1. abc.txt  2. abcd.txt  <- press number`
       and enters numeric pick mode, where pressing `1..9` immediately selects the chosen file.

---

## 6. Signal Handling

Terminator implements explicit signal delivery via X11 event translation:
- **Parent Process Immunization**:
  The Terminator process ignores `SIGINT`, `SIGTSTP`, `SIGQUIT`, and `SIGPIPE`:
  ```c
  signal(SIGINT, SIG_IGN);
  signal(SIGTSTP, SIG_IGN);
  signal(SIGQUIT, SIG_IGN);
  signal(SIGPIPE, SIG_IGN);
  ```
  This ensures that Terminator itself never stops or crashes due to terminal signals.

- **Routing Signals from X11 Events**:
  Because all user keystrokes arrive through Xlib `KeyPress` events rather than standard terminal line disciplines:
  - **`Ctrl+C` Event**:
    If a foreground process group is registered (`tab->control->fg_pid > 0`), the shell delivers `kill(-tab->control->fg_pid, SIGINT)`. If `multiWatch` is running, its cancellation flag in the same shared control block is set. If the user is typing a command, the line is cleared and `^C` is appended to the buffer.
  - **`Ctrl+Z` Event**:
    If a foreground process group is running, the shell delivers `kill(-tab->control->fg_pid, SIGTSTP)`. The shell's `waitpid(..., WUNTRACED)` receives `WIFSTOPPED`, moves the process to `tab->jobs` with status `JOB_STOPPED`, prints `[<id>]+ Stopped <cmd>`, and returns the prompt.

---

## 7. Bash Script Interpreter Architecture

Rather than executing external shells, Terminator interprets bash scripts (`./script.sh`, `bash script.sh`, `source script.sh`) directly.

### 7.1 Parser & Syntax Validator
Before running a script, Terminator performs an upfront syntax validation pass (`script_check_syntax`):
- Verifies that every `if` statement has a matching `fi`.
- Verifies that `elif`, `else`, and `then` only appear inside active `if` blocks.
- Checks bracket closure `[` ... `]`.
- Syntax errors are reported with line numbers, and the script is rejected without running any commands.

### 7.2 Execution State Machine
Scripts are interpreted sequentially using a nested conditional stack:

```c
typedef struct {
    bool branch_taken; /* True if if/elif condition already succeeded */
    bool active;       /* True if statements in this branch should execute */
} IfBlockState;

IfBlockState if_stack[32];
int if_top;
```

- When an `if` or `elif` block is reached, its condition is evaluated. If true and no prior branch was taken, `active = true`.
- When `else` is reached, `active = true` only if no prior branch was taken in this `if` block.
- Commands on active lines undergo variable expansion (`script_expand_line`) and are executed via `shell_execute_line`.

### 7.3 Bracket Evaluation (`[ ... ]`)
The condition evaluator (`script_evaluate_test`) parses bracket expressions:
- **Unary File & String Tests**: `-f` (file), `-d` (directory), `-e` (exists), `-s` (non-empty size), `-z` (empty string), `-n` (non-empty string).
- **Binary String Tests**: `=`, `==`, `!=`.
- **Binary Integer Tests**: `-eq`, `-ne`, `-lt`, `-le`, `-gt`, `-ge`.

---

## 8. Hotkey Engine & Runtime Configuration

Key combinations are managed dynamically:
- Default bindings are initialized into a configuration table.
- At startup, Terminator reads `~/.terminatorrc` (or `.terminatorrc`).
- The parser verifies that key combos are valid X11 keysyms and checks for binding collisions across actions. If a collision occurs, the offending entry is rejected with a warning and falls back to the default binding.
- Runtime modification is available via the `bindkey` built-in:
  ```bash
  user@terminator> bindkey MOVE_HOME Ctrl+A
  ```
  Changes are immediately serialized to `~/.terminatorrc` and persist across restarts.
