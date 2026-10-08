# Terminator — Multi-Tab X11 Terminal Emulator & Shell in C

Terminator is a Linux terminal emulator and shell written in C using **Xlib (X11)**. It provides a tabbed terminal interface and a built-in shell that supports command execution, pipelines of arbitrary length, I/O redirection, background job control, searchable history (exact match and Longest Common Substring), filename autocompletion, parallel command monitoring (`multiWatch`), and an internal interpreter for Bash scripts with nested `if/elif/else/fi` conditional logic.

Terminator operates in two execution modes: **Thread Mode** (default) and **Process Mode** (`useProcess=True`), maintaining strict working directory and job isolation between tabs while synchronizing a persistent, shared 10,000-command history using shared memory and POSIX semaphores.

---

## Table of Contents
1. [Key Features](#key-features)
2. [Prerequisites & Dependencies](#prerequisites--dependencies)
3. [Building the Project](#building-the-project)
4. [Running Terminator](#running-terminator)
   - [Thread Mode (Default)](#1-thread-mode-default)
   - [Process Mode](#2-process-mode)
5. [Usage & Supported Features](#usage--supported-features)
   - [Tabs and Navigation](#tabs-and-navigation)
   - [Command Execution & Built-ins](#command-execution--built-ins)
   - [I/O Redirection & Pipelines](#io-redirection--pipelines)
   - [Multiline Commands & Quoting](#multiline-commands--quoting)
   - [Parallel Command Monitoring (`multiWatch`)](#parallel-command-monitoring-multiwatch)
   - [Searchable History (`Ctrl+R` & `history`)](#searchable-history-ctrlr--history)
   - [Filename Autocompletion (`Tab`)](#filename-autocompletion-tab)
   - [Signal Handling & Job Control](#signal-handling--job-control)
   - [Customizable Hotkeys (`~/.terminatorrc`)](#customizable-hotkeys-terminatorrc)
   - [Internal Bash Script Interpreter](#internal-bash-script-interpreter)
6. [Testing](#testing)
7. [Architecture Overview](#architecture-overview)
8. [Known Limitations](#known-limitations)

---

## Key Features

- **X11 GUI with Native Tabs**: Renders an interactive terminal with tab headers `[ 1: ~/Downloads ] [ 2: /tmp ] [ + ]`. Tabs can be created, switched, and closed via mouse or keyboard shortcuts.
- **Double-Buffered Rendering**: Smooth rendering using an off-screen `Pixmap` backbuffer to prevent screen flickering.
- **Dual Execution Modes**:
  - **Thread Mode**: One process where each tab runs in its own POSIX thread (`pthread`), communicating with the GUI through pipes.
  - **Process Mode**: GUI runs in the parent process; each tab `fork()`s an isolated process. Shared memory (`mmap`) and POSIX semaphores synchronize the history across tabs.
- **Per-Tab Directory Isolation**: Changing directories (`cd`) in one tab never impacts other tabs in either mode.
- **Pipelines & Redirection**: Arbitrary-length pipelines (`cmd1 | cmd2 | ... | cmdN`) combined with input `<` and output `>`, `>>` redirection.
- **Multiline & Quoting Rules**: Automatic line continuation (`>`) on unclosed quotes (`'`, `"`), unbalanced substitutions (`$(...)`, `` `...` ``), or trailing `\`. Nested command substitutions are evaluated innermost-first.
- **Job Control**: Background jobs (`&`), process group isolation (`setpgid`), and management commands (`jobs`, `fg`, `bg`).
- **Signal Handling**: Forwarding `SIGINT` (Ctrl+C) and `SIGTSTP` (Ctrl+Z) to foreground processes via `kill()` while keeping Terminator alive.
- **`multiWatch` Command**: Parallel process execution with `poll`/`select`, 2-second reload timer, formatted timestamps with 52-hyphen separators, and Ctrl+C cancellation.
- **Searchable History**: Up to 10,000 commands saved to `~/.terminator_history`. `Ctrl+R` performs exact matching and Longest Common Substring (LCS > 2) matching.
- **Filename Autocompletion**: `Tab` triggers prefix completion. Single matches complete immediately; multiple matches expand to the Longest Common Prefix (LCP) and display a numbered list for numeric selection.
- **Internal Bash Script Interpreter**: Runs `./script.sh`, `bash script.sh`, and `source script.sh` directly with support for variables, `$#`, `$?`, `$1..$9`, and nested `if/elif/else/fi` with bracket tests (`[ ... ]`).

---

## Prerequisites & Dependencies

Terminator requires standard POSIX C build tools and **Xlib** headers.

### Ubuntu / Debian
```bash
sudo apt-get update
sudo apt-get install -y build-essential libx11-dev
```

### Fedora / RHEL
```bash
sudo dnf install -y gcc make libX11-devel
```

### Arch Linux
```bash
sudo pacman -S base-devel libx11
```

### macOS (Development & Testing)
Terminator can also be compiled on macOS using Apple Clang and XQuartz:
```bash
brew install --cask xquartz
```

---

## Building the Project

Compile the binary with `make`:
```bash
make
```
This generates the `./terminator` executable.

To clean build artifacts:
```bash
make clean
```

---

## Running Terminator

### 1. Thread Mode (Default)
In thread mode, Terminator runs as a single process where each tab runs inside a separate POSIX thread:
```bash
./terminator
```

### 2. Process Mode
In process mode, the parent process runs the GUI and each tab is an isolated child process created via `fork()`:
```bash
./terminator useProcess=True
```
*(Also accepts `useProcess=true` or `-p`)*

In both modes:
- External commands run in child processes (`fork() + execvp()`).
- History remains fully shared and synchronized across tabs.
- Crashing or exiting one tab does not affect other tabs or the GUI.

---

## Usage & Supported Features

### Tabs and Navigation
- **New Tab**: Click `[ + ]` on the tab bar, or press `Ctrl+Shift+T`.
- **Switch Tab**: Click on any tab header `[ <id>: <dir> ]`, or press `Ctrl+Tab` / `Ctrl+Shift+Tab`.
- **Close Tab**: Click `x` on the tab header, middle-click the tab, press `Ctrl+Shift+W`, or press `Ctrl+D` on an empty line.
- **Scroll Buffer**: Use the mouse scroll wheel (Scroll Up/Down) or mouse buttons 4 and 5.

### Command Execution & Built-ins
Terminator supports standard external commands found in `$PATH` along with the following built-ins:
- `cd [dir]`: Changes the current working directory for the active tab (`~`, relative paths, and `..` supported).
- `exit [n]`: Exits the current tab with optional status code `n`.
- `history`: Displays the most recent 1,000 commands with numbered indices.
- `jobs`: Lists background and suspended jobs in the active tab.
- `fg [%id]`: Brings a background or stopped job to the foreground.
- `bg [%id]`: Resumes a stopped job in the background.
- `source <script>`: Interprets a script within the active tab's context.
- `bindkey <action> <combo>`: Dynamically sets a hotkey binding.
- `multiWatch ["cmd1", "cmd2", ...]`: Runs commands in parallel.

Exit status is stored in `$?` after every executed command. Unknown commands output:
```text
terminator: <command>: command not found
```

### I/O Redirection & Pipelines
- **Input Redirection**: `< infile`
- **Output Redirection**: `> outfile` (overwrite) and `>> outfile` (append)
- **Combined Redirection**: `./prog < infile.txt > outfile.txt`
- **Pipelines**: Arbitrary length `cmd1 | cmd2 | ... | cmdN` with `N-1` pipes.
- **Globbing**: Wildcard expansion (`*.txt`, `file?.c`) expanded via `glob()`.

```bash
user@terminator> ls *.txt | wc -l
user@terminator> cat abc.c | sort | head -5
user@terminator> sort < names.txt > sorted.txt
```

### Multiline Commands & Quoting
If Enter is pressed while a command is incomplete, Terminator displays the continuation prompt `> `:
- **Trailing Backslash**: Lines ending with `\` continue on the next line.
- **Unclosed Quotes**: Single `'` and double `"` quotes span across lines.
- **Command Substitution**: `$(...)` and backticks ``` `...` ``` can span lines and nest arbitrarily.

**Quoting Semantics**:
- Single quotes (`'...'`): Fully literal; `$VAR` and substitutions are never expanded.
- Double quotes (`"..."`): Expands `$VAR`, `$?`, and command substitutions.

```bash
user@terminator> echo "Files in $(basename $(pwd)): $(ls | \
> wc -l)"
Files in Terminator: 12
user@terminator> echo 'literal: $HOME' "expanded: $HOME"
literal: $HOME expanded: /home/user
```

### Parallel Command Monitoring (`multiWatch`)
Runs commands in parallel with independent pipes and non-blocking `select()` / `poll()`:
```bash
user@terminator> multiWatch ["date +%T", "ls | wc -l"]
"date +%T", 1790860020:
----------------------------------------------------
18:37:00
----------------------------------------------------
"ls | wc -l", 1790860020:
----------------------------------------------------
3
----------------------------------------------------
^C
user@terminator>
```
- Commands re-run every 2 seconds after finishing.
- Pressing `Ctrl+C` terminates all child processes and returns to the shell prompt.

### Searchable History (`Ctrl+R` & `history`)
- The history file (`~/.terminator_history`) holds the last 10,000 commands.
- `history` displays the 1,000 most recent commands.
- Pressing `Ctrl+R` triggers search mode:
  ```text
  Enter search term: myprog
  ```
  1. If an exact match exists, displays the most recent exact match.
  2. Otherwise, finds and displays all commands sharing the Longest Common Substring (LCS) with the query (if length > 2).
  3. Otherwise, prints `No match for search term in history`.

### Filename Autocompletion (`Tab`)
- Pressing `Tab` completes the word before the cursor based on files in the current tab's `cwd`:
  - **Single match**: Completes the filename (appends `/` for directories, space for files).
  - **Multiple matches**: Extends to the Longest Common Prefix (LCP). If still ambiguous, displays a numbered list:
    ```text
    user@terminator> ./myprog def.txt abc
    1. abc.txt  2. abcd.txt  <- press number
    ```
    Pressing `1` completes `abc.txt`.
  - **No match**: Retains current text without modification.

### Signal Handling & Job Control
- **`Ctrl+C`**: Delivers `SIGINT` to the foreground process group. If no process is running, clears the input line.
- **`Ctrl+Z`**: Delivers `SIGTSTP` to the foreground process group and places it in the stopped jobs list:
  ```text
  [1]+ Stopped sleep 100
  ```
- **`&`**: Runs commands in the background:
  ```bash
  user@terminator> sleep 100 &
  [1] 14205
  ```
- **`jobs`**: Lists active jobs.
- **`fg %1`** and **`bg %1`**: Manage foreground and background status.

### Customizable Hotkeys (`~/.terminatorrc`)
Default keybindings are fully configurable without recompilation via `~/.terminatorrc` or `.terminatorrc`:

| Action | Default Key | Description |
| :--- | :--- | :--- |
| `MOVE_LEFT` | `Left` | Move cursor left |
| `MOVE_RIGHT` | `Right` | Move cursor right |
| `MOVE_HOME` | `Ctrl+A` | Move cursor to beginning of line |
| `MOVE_END` | `Ctrl+E` | Move cursor to end of line |
| `HIST_UP` | `Up` | Browse previous history entry |
| `HIST_DOWN` | `Down` | Browse next history entry |
| `DEL_TO_START` | `Ctrl+U` | Delete from cursor to line start |
| `DEL_TO_END` | `Ctrl+K` | Delete from cursor to line end |
| `DEL_PREV_WORD` | `Ctrl+W` | Delete previous word |
| `CLEAR_SCREEN` | `Ctrl+L` | Clear screen buffer |
| `EOF_OR_EXIT` | `Ctrl+D` | Send EOF or close current tab |
| `COPY` | `Ctrl+Shift+C` | Copy input line to X11 clipboard |
| `PASTE` | `Ctrl+Shift+V` | Paste from X11 clipboard |
| `HIST_SEARCH` | `Ctrl+R` | Open searchable history prompt |
| `NEW_TAB` | `Ctrl+Shift+T` | Open a new tab |
| `CLOSE_TAB` | `Ctrl+Shift+W` | Close active tab |
| `NEXT_TAB` | `Ctrl+Tab` | Switch to next tab |
| `PREV_TAB` | `Ctrl+Shift+Tab` | Switch to previous tab |

Conflicts and invalid bindings are reported at startup and fall back to defaults.

### Internal Bash Script Interpreter
Terminator executes scripts directly without delegating to `/bin/bash`:
```bash
./script.sh arg1
bash script.sh arg1
source script.sh arg1
```
Supported script features:
- Variable assignments (`VAR=value`) and expansions (`$VAR`, `${VAR}`).
- Special variables: `$1` through `$9`, `$#` (argument count), `$?` (exit status), `$0` (script path).
- Nested conditional blocks: `if ... then ... elif ... then ... else ... fi`.
- Conditional expressions `[ ... ]`:
  - String tests: `=`, `==`, `!=`, `-z` (empty), `-n` (not empty).
  - Integer tests: `-eq`, `-ne`, `-lt`, `-le`, `-gt`, `-ge`.
  - File tests: `-f` (regular file), `-d` (directory), `-e` (exists), `-s` (non-empty).
- Explicit exits: `exit [n]`.
- Syntax validation: Reports syntax errors (e.g., missing `fi`, unclosed brackets) before execution.

---

## Testing

Terminator comes with a test harness covering internal algorithms, pipeline execution, quoting, and script evaluation:

```bash
make test
```

This runs:
1. `tests/unit_tests`: 28 unit tests validating LCS history search, autocompletion, script evaluation, and quoting.
2. `tests/test_pipes.sh`: Verifies `<`, `>`, `>>`, and multi-stage pipelines.
3. `tests/test_quotes.sh`: Tests literal single quotes, double quote variable expansions, and command substitutions.
4. `tests/test_script.sh`: Validates nested script conditionals, argument handling, and variable assignment.
5. `tests/check.sh`: Runs the script validation test from the course specification.

---

## Architecture Overview

```
                      +-----------------------------+
                      |       X11 GUI Process       |
                      |   (Xlib Window, GC, Font)   |
                      +--------------+--------------+
                                     |
              +----------------------+----------------------+
              |                                             |
     [Thread Mode]                                 [Process Mode]
+-------------------------+                   +-------------------------+
| Tab 1 (pthread)         |                   | Tab 1 (forked process)  |
| - cwd, jobs, line buffer|                   | - cwd, jobs, line buffer|
| - to_tab / from_tab pipe|                   | - to_tab / from_tab pipe|
+-------------------------+                   +-------------------------+
| Tab 2 (pthread)         |                   | Tab 2 (forked process)  |
| - cwd, jobs, line buffer|                   | - cwd, jobs, line buffer|
| - to_tab / from_tab pipe|                   | - to_tab / from_tab pipe|
+-------------------------+                   +-------------------------+
              |                                             |
              +----------------------+----------------------+
                                     |
                                     v
                      +-----------------------------+
                      |   Shared History (mmap)     |
                      |  - POSIX Named Semaphore    |
                      |  - ~/.terminator_history    |
                      +-----------------------------+
```

---

## Known Limitations

1. **Terminal Control Sequences**: Full VT100/ANSI screen-clearing and cursor addressing (e.g., full-screen ncurses applications like `vim` or `htop`) require a full pseudo-terminal (`pty`) layer. Standard terminal commands (`ls`, `cat`, `grep`, `gcc`, `python`, `git`, `top -b`, etc.) are fully supported.
2. **Loops & Functions in Scripts**: In accordance with the course specification, `for`/`while` loops and shell function definitions are not required and are not evaluated in the custom script interpreter.
3. **History Size Limit**: In-memory history is bounded at 10,000 entries (oldest entries roll off).
