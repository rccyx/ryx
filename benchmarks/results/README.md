# Recorded measurements

Original benchmark runs used Debian GCC 14.2.0 on an x86-64 AMD EPYC 9V74 with
`-O3 -DNDEBUG` and LTO disabled. Timing used CPU 4, with five samples of
50,000 iterations per case. The baseline used the original headers and the
optimized run used the first executor revision.

| Files | Measurements |
| --- | --- |
| `*-timing.csv` | 144 cases with median, minimum and maximum in ns/op |
| `*-allocations.csv` | The same cases with allocation calls, requested bytes and peak live requested bytes |
| `*-sizes.txt` | Object sizes in bytes |
| `*-footprint.csv` | Twelve eight-stage workflows with compile time, peak RSS and binary sizes |
| `*-sync-probe.txt` | Five pairs of direct and Ryx eight-stage sync samples at one million iterations |
| `validation.txt` | Test output from the original run |

The combined executable showed a synchronous regression. The isolated sync
probe gave a different result. The cause of the combined regression remains
unresolved. Footprint runs used different system loads.
