mediafoundation_test_st = {}

# D3D11 输入路径的用例自己建 D3D11 设备。
dep_d3d11 = cpp.find_library('d3d11')

foreach codec : mft_codecs
    test_lib = static_library(
        'mediafoundation_test_st_' + codec,
        files(
            'hmft_test_helpers.cpp',
            'hmft_codecapi_test.cpp',
            'hmft_simple_encode_test.cpp',
            'hmft_d3d11_input_test.cpp',
            'stub.cpp',
        ),
        cpp_args : mf_codecs_cpp_args[codec],
        override_options: ['cpp_std=c++20'],
        include_directories: [inc_include, inc_src, inc_gallium, inc_gallium_aux],
        dependencies: [idep_gtest, idep_mesautil, dep_dxheaders, dep_d3d11],
    )
    mediafoundation_test_st += {codec : test_lib}
endforeach