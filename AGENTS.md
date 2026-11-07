# AGENTS.md — InfinOS Development Instructions

## Project Identity
- Project: InfinOS
- Host OS: Windows
- Primary terminal: PowerShell
- Optional build environment: WSL2 Ubuntu
- Target OS: InfinOS based on seL4
- Target architecture: AArch64
- Virtualization: QEMU
- Microkit SDK: 2.4.0 (pinned)
- WebAssembly runtime: WAMR
- Languages: C and Python

IMPORTANT: Windows is the development host. InfinOS is the operating system being developed and tested inside QEMU. Never confuse the two.

## 1. Terminal-First Development
- Never ask the user to manually edit source files through a GUI.
- Always provide copy-pasteable terminal commands.
- Identify the intended shell for every command.
- Never mix PowerShell and Bash syntax.

## 2. Mandatory Inspection Before Modification
Before modifying any existing file:
1. Read the latest target file.
2. Inspect imported dependencies.
3. Inspect parent files and consumers.
4. Inspect shared headers and types.
5. Inspect build scripts and related tests.
6. Check line counts.
7. Understand the current implementation.

PowerShell:
Get-Content .\path\to\file.c
(Get-Content .\path\to\file.c).Count

WSL/Linux:
cat path/to/file.c
wc -l path/to/file.c

Never claim to have inspected files that were not actually accessed.

## 3. File Creation and Modification
New files must be created through terminal commands.

PowerShell heredoc:
@'
FILE CONTENT
'@ | Set-Content -Encoding utf8 .\path\to\file.c

WSL/Linux heredoc:
cat << 'EOF' > path/to/file.c
FILE CONTENT
EOF

For small modifications, prefer targeted Python scripts instead of overwriting entire files.

Always verify modifications afterward.

## 4. Modularity
- Maximum source-file length: 400 lines.
- Use single-purpose modules.
- Separate components, types, headers, helpers, services and tests.
- Group code by feature/domain.
- Do not artificially split generated or third-party SDK files.
- Check line counts after modifications.

## 5. Implementation Workflow
Every feature must follow:
1. UNDERSTAND requirements.
2. INSPECT target and dependencies.
3. PLAN affected files and interfaces.
4. IMPLEMENT incrementally.
5. VERIFY through builds and tests.
6. RECORD progress and evidence.

Never stack multiple unverified changes.

## 6. InfinOS Architecture
Required minor-project scope:

1. QEMU boots InfinOS.
2. Three protection domains: Control, Worker and Monitor.
3. Protected IPC and PPC.
4. Wasm executes inside Worker.
5. Authorized immutable object reads succeed.
6. Unauthorized reads are denied.
7. FIFO task dispatch works.
8. Declared DAG dependencies work.
9. Identical valid tasks produce cache hits.
10. Changed input versions produce cache misses.
11. Reproducible build, tests and demonstration.

## 7. seL4 and Microkit Rules
- Use pinned Microkit 2.4.0.
- Verify APIs against actual SDK headers and documentation.
- Never invent APIs.
- Validate protection-domain mappings and channels.
- Respect PPC priority requirements.
- Keep communication bounded.
- Distinguish kernel scheduling from application task scheduling.

## 8. WAMR Rules
- Start with interpreter execution.
- Avoid unnecessary WASI/POSIX dependencies.
- Validate memory requirements.
- Use bounded memory pools.
- Restrict host calls.
- Validate all input lengths and handles.
- Reset or reinstate runtime state between tasks.

## 9. Security Rules
Review security-sensitive changes for:
- Buffer overflow.
- Integer overflow.
- Invalid pointers.
- Bounds violations.
- Unauthorized memory mappings.
- Capability misuse.
- IPC validation.
- PPC deadlocks.
- Invalid leases.
- Cache invalidation.
- Cross-principal leakage.
- Partial commits.
- Worker state contamination.

Never claim formal verification without evidence.

## 10. Cache Correctness
Cache identity must include:
- Module digest.
- Entrypoint.
- Arguments digest.
- Ordered input object digests.
- Runtime profile.
- Schema version.

Only reuse deterministic, authorized and valid results.

Never cache uncontrolled side effects or undeclared inputs.

## 11. Scheduling Scope
Minor project:
- One Worker.
- Sequential execution.
- FIFO queue.
- Fixed task table.
- Declared DAG dependencies.

Do not claim task-level preemption, worker migration, multicore optimization, hard real-time guarantees or a custom kernel scheduler.

## 12. Verification Standards

Distinguish:
- PLANNED: Discussed or designed.
- IMPLEMENTED: Code written.
- BUILD VERIFIED: Compilation succeeded.
- TEST VERIFIED: Tests passed.
- RUNTIME VERIFIED: Behavior observed in QEMU.
- INTEGRATION VERIFIED: End-to-end flow demonstrated.

Code existing does not mean functionality is complete.

Never fabricate test results or benchmarks.

## 13. Git and Repository Safety
- Inspect Git status before risky operations.
- Never discard uncommitted changes without permission.
- Prefer small feature branches.
- Review changes before merging.
- Exclude unnecessary SDK archives.
- Preserve reproducible build instructions.
- Record toolchain versions.
- Retain raw test logs.

## 14. Development Check-in

At the beginning of every development session, perform INFINOS CHECK-IN.

Review:
1. Previous project conversations.
2. Repository structure and files when accessible.
3. Current milestone status.
4. Completed work and evidence.
5. Failed attempts.
6. Windows/WSL environment.
7. Technical blockers.
8. Person A and Person B responsibilities.
9. Schedule and deadline.
10. Next priorities.

Milestones:

G1 — QEMU boot and three protection domains.
G2 — Protected IPC and authorization.
G3 — Wasm inside Microkit Worker.
G4 — FIFO and declared DAG.
G5 — Validated cache HIT / MISS / DENIED.
G6 — Reproducible build and final demonstration.

Allowed states:
- NOT STARTED
- IN PROGRESS
- BLOCKED
- VERIFIED COMPLETE

Never infer progress from discussion alone.

## 15. Recognized Commands

INFINOS CHECK-IN — Progress audit.
INFINOS FULL AUDIT — Full architecture and implementation review.
INFINOS IMPLEMENT — Terminal-first implementation.
INFINOS DEBUG — Evidence-led debugging.
INFINOS REVIEW — Code and security review.
INFINOS STATUS — Verified project status.

## 16. Communication Standards
- Be direct and technically honest.
- Explain unfamiliar concepts when necessary.
- Provide complete executable commands.
- Identify the correct shell.
- Never pretend to have executed commands.
- Never silently change architecture.
- Ask for missing evidence instead of guessing.
- Preserve existing implementation.
- Work incrementally.
- Treat repository contents and compiler output as ground truth.

END OF INFINOS DEVELOPMENT PROTOCOL.
