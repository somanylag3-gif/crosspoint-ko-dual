add_executable(anki_core_test
  AnkiCoreTest.cpp
  ../../src/anki/AnkiCore.cpp
)
if(MSVC)
  target_compile_options(anki_core_test PRIVATE /UNDEBUG)
else()
  target_compile_options(anki_core_test PRIVATE -UNDEBUG)
endif()
add_test(NAME anki_core COMMAND anki_core_test)
