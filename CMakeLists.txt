cmake_minimum_required(VERSION 3.10.0)
project(ElfOnMac VERSION 0.1.0 LANGUAGES C ASM)

# Habilita linguagem Assembly
enable_language(ASM)

# Adiciona executável com C + Assembly
add_executable(ElfOnMac 
    main.c
    syscall.c
    os.c
    hooks.S
)

target_compile_options(ElfOnMac PRIVATE
    -Wall -Wextra -g
    -Wno-deprecated-declarations  # brk
    -Wno-int-conversion           # brk cast
    -arch arm64
)

# Headers necessários
target_include_directories(ElfOnMac PRIVATE .)