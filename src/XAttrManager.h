#ifndef XAttrManager_H
#define XAttrManager_H

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

class XAttrManager
{
  public:
    explicit XAttrManager(const QString& path, bool keepInheritedAcls = true);

    XAttrManager(const XAttrManager&) = default;
    XAttrManager& operator=(const XAttrManager&) = default;

    bool isValid() const;
    bool isMissing() const;
    const QString& errorString() const;
    bool applyTo(int fileDescriptor);

  private:
    friend class FileAccessTest;

    bool readAttributes(const QByteArray& path);
    bool isSkipableError(int error) const;
    bool isIgnoredAttribute(const QByteArray& name) const;

    QList<QPair<QByteArray, QByteArray>> mAttributes;
    bool mExistingFile = false;
    bool mMissing = false;
    bool mHasAccessAcl = false;
    bool mKeepInheritedAcls = false;
    QString mErrorString;
};
#endif // XAttrManager_H
