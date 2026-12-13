# test_learn が書いた learn.dat から、選んだ語が読める形で出てくるか
execute_process(COMMAND ${TOOL} ${DICT} ${LEARN}
                OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "export_learned failed: ${rc}")
endif()
foreach(word "きしゃ\t貴社\t" "こうえん\t講演\t")
    string(FIND "${out}" "${word}" at)
    if(at LESS 0)
        message(FATAL_ERROR "not found: ${word}")
    endif()
endforeach()
