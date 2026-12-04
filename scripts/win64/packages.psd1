@{
    SystemTools        = @{
        CMake    = @{
            WingetId = 'Kitware.CMake'
            Verify   = 'cmake'
        }
        Git      = @{
            WingetId = 'Git.Git'
            Verify   = 'git'
        }
        Ninja    = @{
            WingetId = 'Ninja-build.Ninja'
            Verify   = 'ninja'
        }
        SevenZip = @{
            WingetId = '7zip.7zip'
            Verify   = 'C:\Program Files\7-Zip\7z.exe'
        }
    }

    WingetPackages = @{
        FFmpeg = @{
            WingetId = 'Gyan.FFmpeg.Shared'
            InstallRoot = 'C:\Program Files\FFmpeg_Shared'
            Verify   = 'C:\Program Files\FFmpeg_Shared\*\bin\ffmpeg.exe'
        }
        VulkanSDK = @{
            WingetId = 'KhronosGroup.VulkanSDK'
            Verify   = 'C:\VulkanSDK\*\Include\vulkan\vulkan.h'
        }
    }

    BinaryPackages = @{
        LLVM = @{
            Version      = "22.1.6"
            InstallRoot  = "C:\Program Files\LLVM_Libs\22.1.6"
            Url          = "https://github.com/llvm/llvm-project/releases/download/llvmorg-22.1.6/clang+llvm-22.1.6-x86_64-pc-windows-msvc.tar.xz"
            Verify       = "C:\Program Files\LLVM_Libs\22.1.6\lib\LLVMCore.lib"
        }
    }

    HeaderOnlyPackages = @{}

    SourcePackages     = @{}

    VcpkgPackages = @{
        glm        = @{}
        eigen3     = @{}
        hidapi     = @{}
        asio       = @{}
        assimp     = @{}
        alembic    = @{}
        freetype   = @{}
        utf8proc   = @{}
        "nlohmann-json" = @{}
        pugixml    = @{}
        zstd       = @{}
        miniz      = @{}
    }

    SpecialPackages    = @{
        VisualStudio = @{
            Verify  = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
            Message = 'Visual Studio with C++ workload required. Download from https://visualstudio.microsoft.com/'
        }
    }

    MayaFlux           = @{
        InstallRoot    = 'C:\MayaFlux'
        Subdirectories = @('include', 'lib', 'bin')
    }
}
