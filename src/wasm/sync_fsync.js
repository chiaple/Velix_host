// Emscripten 5.x 在开启 -sASYNCIFY 时会把 WASI fd_sync (fsync) 设为 async，
// 导致 Qt 的 QSaveFile::commit() 在事件循环回调中触发非法 Asyncify rewind 崩溃。
// 网页版使用内存文件系统 (MEMFS)，将 fd_sync 保持为同步调用即可避免崩溃。
mergeInto(LibraryManager.library, {
  fd_sync__async: false,
  fd_sync__deps: ['$SYSCALLS'],
  fd_sync: function(fd) {
    try {
      var stream = SYSCALLS.getStreamFromFD(fd);
      return (stream.stream_ops && stream.stream_ops.fsync) ? (stream.stream_ops.fsync(stream) || 0) : 0;
    } catch (e) {
      if (typeof FS === 'undefined' || !(e.name === 'ErrnoError')) throw e;
      return e.errno;
    }
  },
});
