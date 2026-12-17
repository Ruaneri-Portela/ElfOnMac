# Execution engines

`native/` contains host-ISA instruction scanners, rewriting, trampolines, register ABI adapters and JIT emitters. `hypervisor/` contains the alternative hardware-trap execution engine. The ELF loader and shared Linux ABI handlers remain separate modules.
