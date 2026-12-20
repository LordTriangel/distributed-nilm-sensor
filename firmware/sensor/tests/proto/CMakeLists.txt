# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(proto_test)

set(SENSOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(VEC_DIR ${SENSOR_DIR}/../../proto/vectors)
set(VEC_H ${CMAKE_CURRENT_BINARY_DIR}/vectors_gen.h)

# Eine Quelle der Wahrheit: die Vektordateien. Der Header wird bei jeder
# Änderung daran neu erzeugt.
file(GLOB VEC_FILES CONFIGURE_DEPENDS ${VEC_DIR}/*.json ${VEC_DIR}/*.hex)
add_custom_command(
  OUTPUT ${VEC_H}
  COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/gen_vectors_h.py ${VEC_DIR} ${VEC_H}
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/gen_vectors_h.py ${VEC_FILES}
  COMMENT "Protokoll-Testvektoren -> vectors_gen.h")
add_custom_target(proto_vectors DEPENDS ${VEC_H})
add_dependencies(app proto_vectors)

target_include_directories(app PRIVATE ${SENSOR_DIR}/include src ${CMAKE_CURRENT_BINARY_DIR})
target_sources(app PRIVATE
  src/main.c
  src/vector_check.c
  ${SENSOR_DIR}/src/net/nilm_proto.c
  ${SENSOR_DIR}/src/net/nilm_proto_cfg.c)
