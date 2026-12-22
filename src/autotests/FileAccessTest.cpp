// clang-format off
/**
 * KDiff3 - Text Diff And Merge Tool
 *
 * SPDX-FileCopyrightText: 2020 Michael Reeves <reeves.87@gmail.com>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 */
// clang-format on

#include <QTest>
#include <QtEndian>
#include <QtGlobal>

#ifdef Q_OS_LINUX
#include <cerrno>
#include <sys/xattr.h>
#include <unistd.h>
#include "../XAttrManager.h"
#endif
#include "../fileaccess.h"
#include "../ProgressProxy.h"
#include "FileAccessJobHandlerMoc.h"

#include <QTemporaryDir>

class FileAccessMoc: public FileAccess
{
  public:
    void setEngine(FileAccessJobHandler* handler)
    {
        if(handler != mJobHandler.get()) mJobHandler.reset(handler);
    }

    void setParent(FileAccessMoc* parent)
    {
        m_pParent = (FileAccess*)parent;
        m_baseDir = parent->m_baseDir;
    }
    void setFileName(const QString& name) { m_name = name; }
    void setUrl(const QUrl& url) { m_url = url; }

    void loadData() override {}
};

#ifdef Q_OS_LINUX
class LocalRenameJobHandler: public FileAccessJobHandlerMoc
{
  public:
    using FileAccessJobHandlerMoc::FileAccessJobHandlerMoc;

    bool rename(const FileAccess& dest) override
    {
        return QFile::rename(mFileAccess->absoluteFilePath(), dest.absoluteFilePath());
    }
};

class LocalBackupFileAccess: public FileAccess
{
  public:
    LocalBackupFileAccess(const QString& path, bool wantToWrite):
        FileAccess(path, wantToWrite)
    {
        mJobHandler = std::make_unique<LocalRenameJobHandler>(this);
    }
};
#endif

class FileAccessTest: public QObject
{
    Q_OBJECT;

  private Q_SLOTS:

    void cancelledWritePreservesDestination_data()
    {
        QTest::addColumn<bool>("existingDestination");
        QTest::newRow("existing-file") << true;
        QTest::newRow("new-file") << false;
    }

    void cancelledWritePreservesDestination()
    {
        QFETCH(bool, existingDestination);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        const QByteArray original("original contents");
        if(existingDestination)
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(original), original.size());
        }

        FileAccess destination(path);
        const QByteArray replacement(200000, 'x');
        signals2::scoped_connection cancel = ProgressProxy::wasCancelled.connect([] { return true; });
        QVERIFY(!destination.writeFile(replacement.constData(), replacement.size()));
        cancel.disconnect();

        QCOMPARE(QFile::exists(path), existingDestination);
        if(existingDestination)
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), original);
        }
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot).size(), existingDestination ? 1 : 0);
    }

    void successfulWritePreservesPermissions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("old"), 3);
        file.close();
        QVERIFY(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const auto permissions = file.permissions();

        FileAccess destination(path);
        const QByteArray replacement("new contents");
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), replacement);
        QCOMPARE(file.permissions(), permissions);
    }

#ifdef Q_OS_LINUX
    void successfulWritePreservesXattrs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("old"), 3);
        file.close();

        const QByteArray encodedPath = QFile::encodeName(path);
        const QByteArray value("a\0b", 3);
        if(setxattr(encodedPath.constData(), "user.kdiff3.binary", value.constData(), value.size(), 0) != 0)
        {
            if(errno == ENOTSUP)
                QSKIP("The temporary filesystem does not support extended attributes.");
            QFAIL("Could not set the test extended attribute.");
        }
        QCOMPARE(setxattr(encodedPath.constData(), "user.kdiff3.empty", "", 0, 0), 0);
        QCOMPARE(setxattr(encodedPath.constData(), "user.Beagle.index", "index", 5, 0), 0);

        XAttrManager preserver(path, false);
        QVERIFY(preserver.isValid());
        QVERIFY(!preserver.applyTo(-1));
        QVERIFY(!preserver.errorString().isEmpty());

        FileAccess destination(path);
        const QByteArray replacement("new contents");
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));

        QByteArray actual(value.size(), '\0');
        QCOMPARE(getxattr(encodedPath.constData(), "user.kdiff3.binary", actual.data(), actual.size()), value.size());
        QCOMPARE(actual, value);
        QCOMPARE(getxattr(encodedPath.constData(), "user.kdiff3.empty", nullptr, 0), 0);
        QCOMPARE(getxattr(encodedPath.constData(), "user.Beagle.index", nullptr, 0), -1);
        QCOMPARE(errno, ENODATA);
    }

    void writeAfterBackupPreservesXattrs_data()
    {
        QTest::addColumn<bool>("wantToWrite");
        QTest::newRow("default-mode") << false;
        QTest::newRow("write-mode") << true;
    }

    void writeAfterBackupPreservesXattrs()
    {
        QFETCH(bool, wantToWrite);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("old"), 3);
        file.close();

        const QByteArray encodedPath = QFile::encodeName(path);
        const QByteArray value("backup-preserved");
        const QByteArray changedValue("changed-before-backup");
        const QByteArray backupValue("changed-after-backup");
        const QByteArray backupPath = QFile::encodeName(path + ".orig");
        const QByteArray replacement("new contents");
        QByteArray actual(changedValue.size(), '\0');
        if(setxattr(encodedPath.constData(), "user.kdiff3.backup", value.constData(), value.size(), 0) != 0)
        {
            if(errno == ENOTSUP)
                QSKIP("The temporary filesystem does not support extended attributes.");
            QFAIL("Could not set the test extended attribute.");
        }

        LocalBackupFileAccess destination(path, wantToWrite);
        QCOMPARE(setxattr(encodedPath.constData(), "user.kdiff3.backup", changedValue.constData(), changedValue.size(), 0), 0);
        QVERIFY2(destination.createBackup(".orig"), qPrintable(destination.getStatusText()));
        QCOMPARE(setxattr(backupPath.constData(), "user.kdiff3.backup", backupValue.constData(), backupValue.size(), 0), 0);
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));

        QCOMPARE(getxattr(encodedPath.constData(), "user.kdiff3.backup", actual.data(), actual.size()), changedValue.size());
        QCOMPARE(actual, changedValue);
        actual.resize(backupValue.size());
        QCOMPARE(getxattr(backupPath.constData(), "user.kdiff3.backup", actual.data(), actual.size()), backupValue.size());
        QCOMPARE(actual, backupValue);
        QCOMPARE(setxattr(encodedPath.constData(), "user.kdiff3.backup", value.constData(), value.size(), 0), 0);
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));
        actual.resize(value.size());
        QCOMPARE(getxattr(encodedPath.constData(), "user.kdiff3.backup", actual.data(), actual.size()), value.size());
        QCOMPARE(actual, value);
    }

    void writeAfterBackupPreservesAccessAcl()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();

        const QByteArray encodedPath = QFile::encodeName(path);
        QByteArray acl = QByteArray::fromHex("02000000"
                                             "01000700ffffffff"
                                             "0200050000000000"
                                             "04000500ffffffff"
                                             "10000500ffffffff"
                                             "20000000ffffffff");
        QByteArray actual(acl.size(), '\0');
        qToLittleEndian<quint32>(getuid(), reinterpret_cast<uchar*>(acl.data() + 16));
        if(setxattr(encodedPath.constData(), "system.posix_acl_access", acl.constData(), acl.size(), 0) != 0)
        {
            if(errno == ENOTSUP)
                QSKIP("The temporary filesystem does not support access ACLs.");
            QFAIL("Could not set the test access ACL.");
        }
        QCOMPARE(getxattr(encodedPath.constData(), "system.posix_acl_access", actual.data(), actual.size()), acl.size());
        acl = actual;
        const auto permissions = file.permissions();

        LocalBackupFileAccess destination(path, false);
        QVERIFY2(destination.createBackup(".orig"), qPrintable(destination.getStatusText()));
        QVERIFY(QFile::setPermissions(path + ".orig", QFile::ReadOwner | QFile::WriteOwner));
        QVERIFY2(destination.writeFile("new", 3), qPrintable(destination.getStatusText()));
        QCOMPARE(getxattr(encodedPath.constData(), "system.posix_acl_access", actual.data(), actual.size()), acl.size());
        QCOMPARE(actual, acl);
        QCOMPARE(file.permissions(), permissions);
    }

    void writePreservesRecreatedDestinationXattrs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const QByteArray encodedPath = QFile::encodeName(path);
        const QByteArray oldValue("old");
        const QByteArray newValue("new");
        QByteArray actual(newValue.size(), '\0');
        if(setxattr(encodedPath.constData(), "user.kdiff3.test", oldValue.constData(), oldValue.size(), 0) != 0)
        {
            if(errno == ENOTSUP)
                QSKIP("The temporary filesystem does not support extended attributes.");
            QFAIL("Could not set the test extended attribute.");
        }

        LocalBackupFileAccess destination(path, true);
        QVERIFY2(destination.createBackup(".orig"), qPrintable(destination.getStatusText()));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        QCOMPARE(setxattr(encodedPath.constData(), "user.kdiff3.test", newValue.constData(), newValue.size(), 0), 0);
        QVERIFY2(destination.writeFile("new", 3), qPrintable(destination.getStatusText()));
        QCOMPARE(getxattr(encodedPath.constData(), "user.kdiff3.test", actual.data(), actual.size()), newValue.size());
        QCOMPARE(actual, newValue);
    }

    void writePreservesXattrsIfBackupDisappears()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const QByteArray encodedPath = QFile::encodeName(path);
        const QByteArray value("cached");
        QByteArray actual(value.size(), '\0');
        if(setxattr(encodedPath.constData(), "user.kdiff3.backup", value.constData(), value.size(), 0) != 0)
        {
            if(errno == ENOTSUP)
                QSKIP("The temporary filesystem does not support extended attributes.");
            QFAIL("Could not set the test extended attribute.");
        }

        LocalBackupFileAccess destination(path, false);
        QVERIFY2(destination.createBackup(".orig"), qPrintable(destination.getStatusText()));
        QVERIFY(QFile::remove(path + ".orig"));
        QVERIFY2(destination.writeFile("new", 3), qPrintable(destination.getStatusText()));
        QCOMPARE(getxattr(encodedPath.constData(), "user.kdiff3.backup", actual.data(), actual.size()), value.size());
        QCOMPARE(actual, value);
    }

    void restrictedXattrFilter()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const XAttrManager preserver(dir.path(), false);
        QVERIFY(preserver.isValid());
        QVERIFY(preserver.isIgnoredAttribute("security.capability"));
        QVERIFY(preserver.isIgnoredAttribute("security.custom"));
        QVERIFY(!preserver.isIgnoredAttribute("security.selinux"));
        QVERIFY(preserver.isIgnoredAttribute("security.selinux.extra"));
        QVERIFY(preserver.isIgnoredAttribute("trusted.custom"));
        QVERIFY(!preserver.isIgnoredAttribute("user.security.custom"));
        QVERIFY(!preserver.isIgnoredAttribute("user.trusted.custom"));
        QVERIFY(!preserver.isIgnoredAttribute("system.posix_acl_access"));
    }

    void successfulWriteIgnoresRestrictedXattrs_data()
    {
        QTest::addColumn<QByteArray>("name");
        QTest::addColumn<QByteArray>("value");
        QTest::newRow("security") << QByteArray("security.capability")
                                  << QByteArray::fromHex("0100000200040000000000000000000000000000");
        QTest::newRow("trusted") << QByteArray("trusted.kdiff3.test") << QByteArray("test");
    }

    void successfulWriteIgnoresRestrictedXattrs()
    {
        QFETCH(QByteArray, name);
        QFETCH(QByteArray, value);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("old"), 3);
        file.close();

        const QByteArray encodedPath = QFile::encodeName(path);
        if(setxattr(encodedPath.constData(), name.constData(), value.constData(), value.size(), 0) != 0)
        {
            const int error = errno;
            if(error == ENOTSUP || error == EPERM || error == EACCES)
                QSKIP("The filesystem or process does not allow this extended attribute.");
            QFAIL("Could not set the test extended attribute.");
        }

        FileAccess destination(path);
        const QByteArray replacement("new contents");
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));
        QCOMPARE(getxattr(encodedPath.constData(), name.constData(), nullptr, 0), -1);
        QCOMPARE(errno, ENODATA);
    }
#endif

#ifdef Q_OS_LINUX
    void successfulWritePreservesInheritedAcl()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("result.txt");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("old"), 3);
        file.close();
        const auto permissions = file.permissions();

        const QByteArray encodedPath = QFile::encodeName(path);
        QCOMPARE(getxattr(encodedPath.constData(), "system.posix_acl_access", nullptr, 0), -1);
        QCOMPARE(errno, ENODATA);

        const QByteArray defaultAcl = QByteArray::fromHex("02000000"
                                                          "01000700ffffffff"
                                                          "0200050039300000"
                                                          "04000500ffffffff"
                                                          "10000500ffffffff"
                                                          "20000000ffffffff");
        const QByteArray encodedDir = QFile::encodeName(dir.path());
        if(setxattr(encodedDir.constData(), "system.posix_acl_default", defaultAcl.constData(), defaultAcl.size(), 0) != 0)
        {
            if(errno == ENOTSUP)
                QSKIP("The temporary filesystem does not support ACLs.");
            QFAIL("Could not set the test default ACL.");
        }

        FileAccess destination(path);
        const QByteArray replacement("new contents");
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));
        QVERIFY(getxattr(encodedPath.constData(), "system.posix_acl_access", nullptr, 0) > 0);
        QCOMPARE(file.permissions(), permissions);

        const QString newPath = dir.filePath("new.txt");
        FileAccess newDestination(newPath);
        QVERIFY(newDestination.writeFile(replacement.constData(), replacement.size()));
        const QByteArray encodedNewPath = QFile::encodeName(newPath);
        QVERIFY(getxattr(encodedNewPath.constData(), "system.posix_acl_access", nullptr, 0) > 0);

        XAttrManager xattrManager(path, false);
        QVERIFY(xattrManager.isValid());
        const QString inheritedAclPath = dir.filePath("inherited-acl.txt");
        QFile inheritedAclFile(inheritedAclPath);
        QVERIFY(inheritedAclFile.open(QIODevice::WriteOnly));
        QVERIFY(getxattr(QFile::encodeName(inheritedAclPath).constData(), "system.posix_acl_access", nullptr, 0) > 0);
        QVERIFY(xattrManager.applyTo(inheritedAclFile.handle()));
        QVERIFY(getxattr(QFile::encodeName(inheritedAclPath).constData(), "system.posix_acl_access", nullptr, 0) > 0);
    }
#endif

    void successfulWriteThroughSymlink()
    {
#ifdef Q_OS_WIN
        QSKIP("QFile::link creates shortcuts on Windows.");
#else
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString target = dir.filePath("target.txt");
        const QString link = dir.filePath("link.txt");
        QFile file(target);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("old"), 3);
        file.close();
        QVERIFY(QFile::link(target, link));

    #ifdef Q_OS_LINUX
        const QByteArray encodedTarget = QFile::encodeName(target);
        const QByteArray attribute("symlink target");
        const bool hasXattrs = setxattr(encodedTarget.constData(), "user.kdiff3.test", attribute.constData(), attribute.size(), 0) == 0;
        if(!hasXattrs)
            QVERIFY(errno == ENOTSUP);
    #endif
        FileAccess destination(link);
        const QByteArray replacement("new contents");
        QVERIFY(destination.writeFile(replacement.constData(), replacement.size()));
        QVERIFY(QFileInfo(link).isSymLink());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), replacement);
    #ifdef Q_OS_LINUX
        if(hasXattrs)
        {
            QByteArray actual(attribute.size(), '\0');
            QCOMPARE(getxattr(encodedTarget.constData(), "user.kdiff3.test", actual.data(), actual.size()), attribute.size());
            QCOMPARE(actual, attribute);
        }
    #endif
#endif
    }

    void writeEmptyFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("empty.txt");
        FileAccess destination(path);
        QVERIFY(destination.writeFile("", 0));
        QVERIFY(QFile::exists(path));
        QCOMPARE(QFileInfo(path).size(), 0);
    }

    void parentDir()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        FileAccess file(dir.filePath("child.txt"));

        QCOMPARE(file.parentDir().absolutePath(), dir.path());
    }

    void testFileRelPath()
    {
        FileAccessMoc mocFile, mocRoot, mocFile2;

        mocRoot.setEngine(new FileAccessJobHandlerMoc(&mocRoot));
        mocFile.setEngine(new FileAccessJobHandlerMoc(&mocFile));
        mocFile2.setEngine(new FileAccessJobHandlerMoc(&mocFile2));

        //Check remote url.
        mocRoot.setFile(u8"fish://i@0.0.0.0/root");
        QCOMPARE(mocRoot.fileRelPath(), u8"");

        mocFile.setFile(u8"fish://i@0.0.0.0/root/x");
        mocFile.setParent(&mocRoot);
        QCOMPARE(mocFile.fileRelPath(), QStringLiteral("x"));

        mocFile2.setFile("fish://i@0.0.0.0/root/x/y");
        mocFile2.setParent(&mocFile);
        QCOMPARE(mocFile2.fileRelPath(), QStringLiteral("x/y"));
    }

    void testUrl()
    {
#ifndef Q_OS_WIN
        const QString expected = "/dds/root";
        const QString expected2 = "file:///dds/root";
#else
        const QString expected = "C:/dds/root";
        const QString expected2 = "file:///C:/dds/root";
#endif // !Q_OS_WIN
        FileAccessMoc mocFile;

        mocFile.setEngine(new FileAccessJobHandlerMoc(&mocFile));

        //Sanity check FileAccess::url by directly setting the url.
        mocFile.setFileName(u8"root");
        mocFile.setUrl(QUrl("fish://i@0.0.0.0/root"));
        QCOMPARE(mocFile.url(), QUrl("fish://i@0.0.0.0/root"));

        //Now check that setFile does what its supposed to
        mocFile.setFile(QUrl("fish://i@0.0.0.0/root"));
        QCOMPARE(mocFile.url(), QUrl("fish://i@0.0.0.0/root"));

        mocFile.setFile(QUrl(expected));
        QCOMPARE(mocFile.url(), QUrl(expected));
        //Try the QString version
        mocFile.setFile("fish://i@0.0.0.0/root");
        QCOMPARE(mocFile.url(), QUrl("fish://i@0.0.0.0/root"));

        mocFile.setFile(expected);
        QCOMPARE(mocFile.url(), QUrl(expected2));
    }

    void testIsLocal()
    {
        FileAccessMoc mocFile;

        mocFile.setEngine(new FileAccessJobHandlerMoc(&mocFile));

        QVERIFY(!FileAccess::isLocal(QUrl("fish://i@0.0.0.0/root")));
        QVERIFY(FileAccess::isLocal(QUrl("file:///dds/root")));
        QVERIFY(FileAccess::isLocal(QUrl("/dds/root")));
        //Check remote url.
        mocFile.setFile("fish://i@0.0.0.0/root");
        QVERIFY(!mocFile.isLocal());

        //Check local file.
        mocFile.setFile(QStringLiteral("file:///dds/root"));
        QVERIFY(mocFile.isLocal());
        //Path only
        mocFile.setFile(QStringLiteral("/dds/root"));
        QVERIFY(mocFile.isLocal());
    }

    void testAbsolutePath()
    {
#ifndef Q_OS_WIN
        const QString expected = "/dds/root";
#else
        const QString expected = "c:/dds/root";
#endif // !Q_OS_WIN
        FileAccessMoc mocFile;
        mocFile.setEngine(new FileAccessJobHandlerMoc(&mocFile));

        const QUrl url = QUrl("fish://i@0.0.0.0/root");

        QCOMPARE(FileAccess::prettyAbsPath(url), url.toDisplayString());
        QCOMPARE(FileAccess::prettyAbsPath(QUrl("file:///dds/root")).toLower(), expected);
        QCOMPARE(FileAccess::prettyAbsPath(QUrl("/dds/root")).toLower(), expected);
        QCOMPARE(FileAccess::prettyAbsPath(QUrl("c:/dds/root")).toLower(), "c:/dds/root");
        //work around for bad path in windows drop event urls. (Qt 5.15.2 affected)
#ifndef Q_OS_WIN
        QCOMPARE(FileAccess::prettyAbsPath(QUrl("file:///c:/dds/root")).toLower(), "/c:/dds/root");
#else
        QCOMPARE(FileAccess::prettyAbsPath(QUrl("file:///c:/dds/root")).toLower(), "c:/dds/root");
#endif // !Q_OS_WIN

        mocFile.setFile(url);
        QCOMPARE(mocFile.prettyAbsPath(), url.toDisplayString());

        mocFile.setFile(QUrl("file:///dds/root"));
        QCOMPARE(mocFile.prettyAbsPath().toLower(), expected);

        mocFile.setFile(QUrl("/dds/root"));
        QCOMPARE(mocFile.prettyAbsPath().toLower(), expected);

        mocFile.setFile(QStringLiteral("file:///dds/root"));
        QCOMPARE(mocFile.prettyAbsPath().toLower(), expected);

        mocFile.setFile(QStringLiteral("/dds/root"));
        QCOMPARE(mocFile.prettyAbsPath().toLower(), expected);
    }

    void liveTest()
    {
        QTemporaryFile testFile;
        QVERIFY(testFile.open());
        FileAccess fileData(testFile.fileName());
        QCOMPARE(fileData.prettyAbsPath(), testFile.fileName());
        QVERIFY(fileData.isValid());
        QVERIFY(fileData.isLocal());
        QVERIFY(fileData.isNormal());
        QVERIFY(fileData.isReadable());
        QVERIFY(fileData.isWritable());
        QVERIFY(fileData.getStatusText().isEmpty());
        //sanity check
        QVERIFY(!fileData.isSymLink());
        QVERIFY(!fileData.isDir());
        QVERIFY(fileData.isFile());

        testFile.write("\n\n7\n");
        testFile.close();
        char buf[4] = {0, 0, 0, 0};
        bool r = fileData.readFile(buf, 1);
        QVERIFY(r);
        QVERIFY(fileData.getStatusText().isEmpty());

        r = fileData.open(QFile::ReadOnly);
        QVERIFY(r);
        QVERIFY(fileData.getStatusText().isEmpty());
        fileData.close();

        fileData.setFile("xyz");
        QCOMPARE(fileData.fileName(), "xyz");
        r = fileData.open(QFile::ReadOnly);
        QVERIFY(!r);
        QVERIFY(!fileData.getStatusText().isEmpty());

        fileData.setFile(testFile.fileName());
        r = fileData.open(QFile::ReadOnly);
        QVERIFY(r);
        QVERIFY(fileData.getStatusText().isEmpty());
    }
};

QTEST_APPLESS_MAIN(FileAccessTest);

#include "FileAccessTest.moc"
