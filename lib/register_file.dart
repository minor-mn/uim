import 'dart:ffi';
import 'dart:io';

import 'package:ffi/ffi.dart';

/// The latest yank of any uim of this user, in ~/.local/state/uim/register,
/// for terminals that keep no shared register (OSC 7520). ciphr-sshc shares
/// the same file with the uims on servers. It holds what OSC 7520 does:
/// `line;Base64` or `char;Base64`.
class RegisterFile {
  RegisterFile(this.path);

  /// The file of the user running uim; there is none without `$HOME`.
  factory RegisterFile.forUser() {
    final home = Platform.environment['HOME'];
    return RegisterFile(
      home == null ? null : '$home/.local/state/uim/register',
    );
  }

  final String? path;

  /// The contents, or null if the file cannot be read.
  String? read() {
    final p = path;
    if (p == null) return null;
    try {
      return File(p).readAsStringSync();
    } on FileSystemException {
      return null;
    }
  }

  /// Replaces the contents by a rename, so no other uim reads half of them.
  /// Only the user can read the file. Returns whether it worked.
  bool write(String contents) {
    final p = path;
    if (p == null) return false;
    try {
      File(p).parent.createSync(recursive: true);
      final tmp = File('$p.$pid.tmp')..writeAsStringSync('');
      _makePrivate(tmp.path);
      tmp.writeAsStringSync(contents);
      tmp.renameSync(p);
      return true;
    } on FileSystemException {
      return false;
    }
  }

  static void _makePrivate(String path) {
    final chmod = DynamicLibrary.process()
        .lookupFunction<
          Int Function(Pointer<Utf8>, UnsignedInt),
          int Function(Pointer<Utf8>, int)
        >('chmod');
    using((arena) => chmod(path.toNativeUtf8(allocator: arena), 0x180)); // 0600
  }
}
