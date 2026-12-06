require 'shellwords'

MRuby::Gem::Specification.new('mruby-onig-regexp') do |spec|
  spec.license = 'MIT'
  spec.authors = 'mattn'
  spec.add_dependency 'mruby-string-ext', core: 'mruby-string-ext'

  def spec.bundle_onigmo
    return if @onigmo_bundled
    @onigmo_bundled = true

    visualcpp = ENV['VisualStudioVersion'] || ENV['VSINSTALLDIR']

    require 'open3'

    # remove libonig, instead link directly against pthread
    unless ENV['OS'] == 'Windows_NT' || build.kind_of?(MRuby::CrossBuild)
      linker.libraries = ['pthread']
    end

    version = '6.2.0'
    oniguruma_dir = "#{build_dir}/onigmo-#{version}"
    oniguruma_lib = libfile "#{oniguruma_dir}/.libs/libonigmo"
    unless ENV['OS'] == 'Windows_NT'
      oniguruma_lib = libfile "#{oniguruma_dir}/.libs/libonigmo"
    else
      if ENV['PROCESSOR_ARCHITECTURE'] == 'AMD64'
        oniguruma_lib = libfile "#{oniguruma_dir}/build_x86-64/libonigmo"
      else
        oniguruma_lib = libfile "#{oniguruma_dir}/build_i686/libonigmo"
      end
    end
    header = "#{oniguruma_dir}/onigmo.h"

    task :clean do
      FileUtils.rm_rf [oniguruma_dir]
    end

    file header do |t|
      FileUtils.mkdir_p oniguruma_dir
      Dir.chdir(build_dir) do
        _pp 'extracting', "onigmo-#{version}"
        `gzip -dc "#{dir}/onigmo-#{version}.tar.gz" | tar xf -`
      end
    end

    def run_command(env, command)
      unless system(env, command)
        fail "#{command} failed"
      end
    end

    libonig_objs_dir = "#{oniguruma_dir}/libonig_objs"
    libmruby_a = libfile("#{build.build_dir}/lib/libmruby")
    objext = visualcpp ? '.obj' : '.o'

    file oniguruma_lib => header do |t|
      Dir.chdir(oniguruma_dir) do
        cc = "#{build.cc.command} #{build.cc.flags.join(' ')}"
        if build.kind_of? MRuby::CrossBuild
          # configure links a test program; the bare ARM toolchain has no
          # _exit, so link the no-syscall stubs (the library itself is only
          # compiled here, then linked by the firmware's linker script)
          cc += ' -specs=nosys.specs'
        end
        e = {
          'CC' => cc,
          'CXX' => "#{build.cxx.command} #{build.cxx.flags.join(' ')}",
          'LD' => "#{build.linker.command} #{build.linker.flags.join(' ')}",
          'AR' => build.archiver.command }
        unless ENV['OS'] == 'Windows_NT'
          if build.kind_of? MRuby::CrossBuild
            # configure must know this is a cross build (it then does not try
            # to run the test programs); derive the triplet from the compiler
            target = build.host_target ||
                     File.basename(build.cc.command.to_s).sub(/-gcc.*\z/, '')
            host = "--host #{target}"
          end

          _pp 'autotools', oniguruma_dir
          run_command e, './autogen.sh' if File.exist? 'autogen.sh'
          run_command e, "./configure --disable-shared --enable-static #{host}"
          # sgnano: the firmware has no libc malloc (src/mem/vmem.c makes
          # _sbrk fail), so send every Onigmo allocation to mrb_basic_alloc_func
          # (the PSRAM TLSF heap).  st.c uses malloc/free directly, hence all
          # four names, not just Onigmo's xmalloc/xfree.
          alloc = %W[
            -Dmalloc=sgnano_onig_malloc -Drealloc=sgnano_onig_realloc
            -Dcalloc=sgnano_onig_calloc -Dfree=sgnano_onig_free
            -include #{Shellwords.escape(File.expand_path('src/sgnano_onig_alloc.h', __dir__))}
          ].join(' ')
          make_cc = "#{cc} #{alloc}"
          run_command e, "make -j#{$rake_jobs || 1} libonigmo.la onigmo.pc CC=#{Shellwords.escape(make_cc)}"
        else
          run_command e, 'cmd /c "copy /Y win32 > NUL"'
          if visualcpp
            run_command e, 'nmake -f Makefile'
          else
            run_command e, 'make -f Makefile.mingw'
          end
        end
      end

      FileUtils.mkdir_p libonig_objs_dir
      Dir.chdir(libonig_objs_dir) do
        unless visualcpp
          `ar x #{oniguruma_lib}`
        else
          winname = oniguruma_lib.gsub(%'/', '\\')
          `lib -nologo -list #{winname}`.each_line do |line|
            line.chomp!
            `lib -nologo -extract:#{line} #{winname}`
          end
        end
      end
      file libmruby_a => Dir.glob("#{libonig_objs_dir}/*#{objext}")
    end

    if File.exist? oniguruma_lib
      objs = Dir.glob("#{libonig_objs_dir}/*#{objext}")
      file libmruby_a => objs
      objs.each{|obj| file obj => oniguruma_lib }
    end

    cc.include_paths << oniguruma_dir
    cc.defines += ['HAVE_ONIGMO_H']
    file "#{dir}/src/mruby_onig_regexp.c" => oniguruma_lib
  end

  # sgnano: always use the bundled, patched Onigmo 6.2.0.  Do not pick up a
  # system libonig/libonigmo: it would not contain the 2026-10-23 security
  # fixes that this tarball has (CVE-2026-89078 / 93577 / 97229 / 110264).
  spec.bundle_onigmo
end
