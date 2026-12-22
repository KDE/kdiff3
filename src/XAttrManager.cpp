#include "compat.h"

#include "XAttrManager.h"
#include "Logging.h"

#ifdef Q_OS_LINUX
#include <cerrno>
#include <cstring>
#include <sys/xattr.h>

#include <QFile>

XAttrManager::XAttrManager(const QString& path, bool keepInheritedAcls):
    mKeepInheritedAcls(keepInheritedAcls)
{
    const QByteArray encodedPath = QFile::encodeName(path);
    readAttributes(encodedPath);
}

bool XAttrManager::isValid() const
{
    return mErrorString.isEmpty();
}

bool XAttrManager::isMissing() const
{
    return mMissing;
}

const QString& XAttrManager::errorString() const
{
    return mErrorString;
}

bool XAttrManager::applyTo(int fileDescriptor)
{
    int error = 0;
    if(mExistingFile && !mHasAccessAcl && !mKeepInheritedAcls)
    {
        if(fremovexattr(fileDescriptor, "system.posix_acl_access") != 0)
        {
            error = errno;
            if(error != ENODATA && error != ENOTSUP)
            {
                mErrorString = QString::fromLocal8Bit(std::strerror(error));
                return false;
            }
        }
    }

    for(const auto& attribute : mAttributes)
    {
        if(fsetxattr(fileDescriptor, attribute.first.constData(), attribute.second.constData(), attribute.second.size(), 0) != 0)
        {
            error = errno;
            if(isSkipableError(error))
                continue;
            mErrorString = i18n("%1: %2", QString::fromLocal8Bit(attribute.first), QString::fromLocal8Bit(std::strerror(error)));
            return false;
        }
    }
    return true;
}

bool XAttrManager::readAttributes(const QByteArray& path)
{
    QByteArray names;
    bool listed = false;
    qsizetype offset = 0;
    int error = 0;

    for(int attempt = 0; attempt < 4; ++attempt)
    {
        const ssize_t size = listxattr(path.constData(), nullptr, 0);
        ssize_t result = 0;
        error = 0;

        if(size < 0)
        {
            error = errno;
            if(error == ENOENT)
            {
                mMissing = true;
                return true;
            }
            if(error == ENOTSUP)
                return true;
            mErrorString = QString::fromLocal8Bit(std::strerror(error));
            return false;
        }
        names.resize(size);
        result = listxattr(path.constData(), size ? names.data() : nullptr, size);

        if(result >= 0)
        {
            if(size == 0 && result > 0)
                continue;
            else if(result > size)
            {
                mErrorString = i18n("listxattr returned more bytes than the supplied buffer");
                return false;
            }
            names.resize(result);
            listed = true;
            break;
        }
        error = errno;
        if(error != ERANGE)
        {
            mErrorString = QString::fromLocal8Bit(std::strerror(error));
            return false;
        }
    }
    if(!listed)
    {
        mErrorString = i18n("Extended attribute name list changed repeatedly while being read");
        return false;
    }

    mExistingFile = true;
    while(offset < names.size())
    {
        const QByteArray name(names.constData() + offset);
        QByteArray value;
        bool read = false;
        bool skipped = false;

        offset += name.size() + 1;
        if(name == "system.posix_acl_access")
            mHasAccessAcl = true;
        if(isIgnoredAttribute(name))
            continue;

        for(int attempt = 0; attempt < 4; ++attempt)
        {
            const ssize_t size = getxattr(path.constData(), name.constData(), nullptr, 0);
            ssize_t result = 0;
            error = 0;

            if(size < 0)
            {
                error = errno;
                if(isSkipableError(error))
                {
                    skipped = true;
                    break;
                }
                mErrorString = i18n("%1: %2", QString::fromLocal8Bit(name), QString::fromLocal8Bit(std::strerror(error)));
                return false;
            }
            value.resize(size);
            result = getxattr(path.constData(), name.constData(), size ? value.data() : nullptr, size);
            if(result >= 0)
            {
                if(result > size)
                {
                    if(size == 0)
                        continue;
                    mErrorString = i18n("%1: getxattr returned more bytes than the supplied buffer", QString::fromLocal8Bit(name));
                    return false;
                }
                value.resize(result);
                read = true;
                break;
            }
            error = errno;
            if(error != ERANGE)
            {
                if(isSkipableError(error))
                {
                    skipped = true;
                    break;
                }
                mErrorString = i18n("%1: %2", QString::fromLocal8Bit(name), QString::fromLocal8Bit(std::strerror(error)));
                return false;
            }
        }
        if(skipped)
            continue;

        if(!read)
        {
            mErrorString = i18n("%1: extended attribute changed repeatedly while being read", QString::fromLocal8Bit(name));
            return false;
        }
        mAttributes.append(qMakePair(name, value));
    }
    return true;
}

bool XAttrManager::isIgnoredAttribute(const QByteArray& name) const
{
    return name.startsWith("trusted.") || (name.startsWith("security.") && name != "security.selinux") ||
           name.startsWith("xfsroot.") || name.startsWith("user.Beagle.") ||
           name.startsWith("afs.");
}

bool XAttrManager::isSkipableError(int error) const
{
    return (error == EPERM || error == EACCES || error == ENODATA || error == ENOTSUP);
}
#endif
