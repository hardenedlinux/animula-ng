# SPDX-License-Identifier: GPL-2.0-or-later

if(CONFIG_ANIMULA_NG)
  set(ANIMULA_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

  zephyr_include_directories(
    ${ANIMULA_ROOT}
    ${ANIMULA_ROOT}/vos
    ${ANIMULA_ROOT}/sonicboom-lite/include
  )

  zephyr_library_named(animula_ng)

  if(TARGET zephyr_generated_headers)
    add_dependencies(animula_ng zephyr_generated_headers)
  endif()

  if(CONFIG_SIZE_OPTIMIZATIONS)
    set(ANIMULA_OPT_FLAG -Os)
  else()
    set(ANIMULA_OPT_FLAG -O2)
  endif()

  zephyr_library_compile_options(
    ${ANIMULA_OPT_FLAG}
    -fno-strict-overflow
    -fno-strict-aliasing
    -Wframe-larger-than=1024
  )

  zephyr_library_sources(
    ${ANIMULA_ROOT}/core/heap.c
    ${ANIMULA_ROOT}/core/verify.c
    ${ANIMULA_ROOT}/core/interp.c
    ${ANIMULA_ROOT}/core/prim.c
    ${ANIMULA_ROOT}/core/print.c
    ${ANIMULA_ROOT}/core/learn.c
    ${ANIMULA_ROOT}/core/csexp.c
    ${ANIMULA_ROOT}/core/event.c
    ${ANIMULA_ROOT}/core/port.c
    ${ANIMULA_ROOT}/sonicboom-lite/src/learn.c
    ${ANIMULA_ROOT}/sonicboom-lite/src/blake2s.c
    ${ANIMULA_ROOT}/vos/boom/boom_pool.c
    ${CMAKE_CURRENT_SOURCE_DIR}/vos_zephyr.c
  )

  if(CONFIG_ANIMULA_GC_OBG)
    # PUBLIC so callers (e.g. app main.c) see the exact same an_vm layout.
    target_compile_definitions(animula_ng PUBLIC AN_GC_OBG)
  endif()

  if(CONFIG_ANIMULA_PROFILE_RT)
    target_compile_definitions(animula_ng PUBLIC AN_PROFILE_RT)
  endif()
  if(CONFIG_ANIMULA_FEAT_BIGNUM)
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_BIGNUM=1)
  else()
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_BIGNUM=0)
  endif()
  if(CONFIG_ANIMULA_FEAT_UTF8)
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_UTF8=1)
  else()
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_UTF8=0)
  endif()
  if(CONFIG_ANIMULA_FEAT_PORTS)
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_PORTS=1)
  else()
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_PORTS=0)
  endif()
  if(CONFIG_ANIMULA_FEAT_LIBM)
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_LIBM=1)
  else()
    target_compile_definitions(animula_ng PUBLIC AN_FEAT_LIBM=0)
  endif()

  if(DEFINED CONFIG_ANIMULA_MAX_FUNCS)
    target_compile_definitions(animula_ng PUBLIC
      AN_MAX_FUNCS=${CONFIG_ANIMULA_MAX_FUNCS}u)
  endif()
  if(DEFINED CONFIG_ANIMULA_MAX_ACTORS)
    target_compile_definitions(animula_ng PUBLIC
      AN_MAX_ACTORS=${CONFIG_ANIMULA_MAX_ACTORS}u)
  endif()
  if(DEFINED CONFIG_ANIMULA_ACTOR_STACK)
    target_compile_definitions(animula_ng PUBLIC
      AN_ACTOR_STACK=${CONFIG_ANIMULA_ACTOR_STACK}u)
  endif()

  target_link_libraries(animula_ng PUBLIC kernel)
endif()
