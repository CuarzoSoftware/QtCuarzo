#include "HNMenuItem.h"
#include "HNMenu.h"
#include <QHash>

QT_BEGIN_NAMESPACE

// Most recently registered item per MenuRole, so the Heaven app-menu events (About/Settings/Quit)
// can be routed to the application's own role-tagged actions.
static QHash<int, HNMenuItem*> s_roleItems;

HNMenuItem *HNMenuItem::itemForRole(MenuRole role) noexcept
{
    return s_roleItems.value(int(role), nullptr);
}

// Builds the Heaven object of the type currently implied by the item's flags, with all its
// properties applied and (for actions/toggles) the click signal wired to Qt's activated().
static std::shared_ptr<HNObject> makeItemObject(HNMenuItem *item)
{
    std::shared_ptr<HNObject> obj;

    if (item->m_isSeparator)
    {
        obj = HNDivider::Make(item->m_text.toStdString());
    }
    else if (item->m_isCheckable)
    {
        auto toggle = HNToggle::Make(item->m_text.toStdString(), item->m_icon,
                                     item->m_shortcut, item->m_checked, item->m_enabled);
        if (toggle)
            toggle->setStyle(item->m_exclusive ? HNToggle::Style::Radio : HNToggle::Style::Check);
        obj = toggle;
    }
    else
    {
        obj = HNAction::Make(item->m_text.toStdString(), item->m_icon,
                             item->m_shortcut, item->m_enabled);
    }

    if (!obj)
        return obj;

    obj->userData = item;

    if (auto *v = dynamic_cast<HNWithVisible*>(obj.get()))
        v->setVisible(item->m_visible);

    if (obj->type() != HNObject::Divider)
    {
        // The bar's activation token lets a window the action shows (e.g. a dialog) be focused
        obj->onClicked.subscribe(obj.get(), [item](HNObject *o){
            hnUseActivationToken(o->client()->activationToken());
            emit item->activated();
        });

        if (auto *ic = dynamic_cast<HNWithIcon*>(obj.get()))
        {
            if (!item->m_iconPixels.empty())
            {
                ic->setIconPixels(item->m_iconPixels);
                ic->setIconFlat(item->m_iconFlat);
            }
            else if (!item->m_icon.empty())
                ic->setIconFlat(false);
        }
    }

    return obj;
}

// Swaps every (non-submenu) clone's Heaven object for a freshly built one of the correct type,
// re-inserting it at the same position. Used when the item's type changes (separator/checkable).
static void recreateItemClones(HNMenuItem *item)
{
    for (ItemClone *iClone : item->clones)
    {
        if (iClone->subMenu)
            continue; // placed as a submenu; the hidden object is not in the tree

        HNObject *parent = hnParent(iClone->object.get());
        HNObject *before = hnNextSibling(iClone->object.get());

        iClone->object.reset();
        iClone->object = makeItemObject(item);

        if (before)
            hnInsertBefore(iClone->object.get(), before);
        else if (parent)
            hnSetParent(iClone->object.get(), parent);
    }
}

HNMenuItem::HNMenuItem(HNData *data) : QPlatformMenuItem(), m_data(data)
{
}

HNMenuItem::~HNMenuItem()
{
    if (m_menuRole != NoRole && s_roleItems.value(int(m_menuRole)) == this)
        s_roleItems.remove(int(m_menuRole));

    if (menu)
        menu->action = nullptr;

    while (!clones.empty())
    {
        ItemClone *iClone = clones.last();

        if (iClone->subMenu)
            destroyObjectAndChildren(iClone->subMenu->object);

        hnUnlinkSubMenu(iClone);
        iClone->object.reset();
        clones.removeLast();
        delete iClone;
    }

    m_data->commit();
}

void HNMenuItem::setText(const QString &text)
{
    m_text = text;
    m_text = m_text.remove("&");
    const std::string t = m_text.toStdString();

    for (ItemClone *iClone : clones)
    {
        if (iClone->subMenu)
        {
            iClone->subMenu->object->setTitle(t);
            continue;
        }

        if (auto *wt = dynamic_cast<HNWithTitle*>(iClone->object.get()))
            wt->setTitle(t);
    }

    m_data->commit();
}

void HNMenuItem::setIcon(const QIcon &icon)
{
    m_icon = hnIconName(icon);
    m_iconPixels = hnIconPixels(icon, &m_iconFlat); // Only for non-themed icons
    const bool flat = !m_iconPixels.empty() && m_iconFlat;

    const auto apply = [this, flat](HNWithIcon *ic) {
        ic->setIcon(m_icon);
        ic->setIconPixels(m_iconPixels);
        ic->setIconFlat(flat);
    };

    for (ItemClone *iClone : clones)
    {
        if (iClone->subMenu)
            apply(iClone->subMenu->object.get());

        if (auto *ic = dynamic_cast<HNWithIcon*>(iClone->object.get()))
            apply(ic);
    }

    m_data->commit();
}

void HNMenuItem::setMenu(QPlatformMenu *mm)
{
    HNMenu *m = static_cast<HNMenu*>(mm);

    for (ItemClone *iClone : clones)
    {
        if (m)
        {
            HNObject *parent = hnParent(iClone->object.get());
            HNObject *before = hnNextSibling(iClone->object.get());

            hnSetParent(iClone->object.get(), nullptr); // remove the plain item from the tree

            iClone->subMenu = m->createClone(parent);
            iClone->subMenu->parentItem = iClone;

            if (before)
                iClone->subMenu->object->insertBefore(before);
            else if (parent)
                iClone->subMenu->object->setParent(parent);

            iClone->subMenu->object->setTitle(m_text.toStdString());

            if (!m_icon.empty() || !m_iconPixels.empty())
            {
                iClone->subMenu->object->setIcon(m_icon);
                iClone->subMenu->object->setIconPixels(m_iconPixels);
                iClone->subMenu->object->setIconFlat(!m_iconPixels.empty() && m_iconFlat);
            }

            iClone->subMenu->object->setVisible(m_visible && m->m_visible);
        }
        else if (menu && iClone->subMenu)
        {
            HNObject *parent = hnParent(iClone->subMenu->object.get());
            HNObject *before = hnNextSibling(iClone->subMenu->object.get());

            destroyObjectAndChildren(iClone->subMenu->object);
            iClone->subMenu = nullptr;

            if (before)
                hnInsertBefore(iClone->object.get(), before);
            else if (parent)
                hnSetParent(iClone->object.get(), parent);
        }
    }

    if (menu)
        menu->action = nullptr;

    menu = m;

    if (menu)
        menu->action = this;

    m_data->commit();
}

void HNMenuItem::setVisible(bool isVisible)
{
    if (m_visible == isVisible)
        return;

    m_visible = isVisible;

    for (ItemClone *iClone : clones)
    {
        if (iClone->subMenu)
            iClone->subMenu->object->setVisible(isVisible && (!menu || menu->m_visible));

        if (auto *v = dynamic_cast<HNWithVisible*>(iClone->object.get()))
            v->setVisible(isVisible);
    }

    m_data->commit();
}

void HNMenuItem::setIsSeparator(bool isSeparator)
{
    if (m_isSeparator == isSeparator)
        return;

    m_isSeparator = isSeparator;
    recreateItemClones(this);
    m_data->commit();
}

void HNMenuItem::setRole(MenuRole role)
{
    if (m_menuRole == role)
        return;

    if (m_menuRole != NoRole && s_roleItems.value(int(m_menuRole)) == this)
        s_roleItems.remove(int(m_menuRole));

    m_menuRole = role;

    if (role != NoRole)
        s_roleItems.insert(int(role), this);
}

#if QT_CONFIG(shortcut)
void HNMenuItem::setShortcut(const QKeySequence &shortcut)
{
    m_shortcut = hnShortcut(shortcut);

    for (ItemClone *iClone : clones)
        if (auto *ws = dynamic_cast<HNWithShortcut*>(iClone->object.get()))
            ws->setShortcut(m_shortcut);

    m_data->commit();
}
#endif

void HNMenuItem::setCheckable(bool checkable)
{
    if (m_isCheckable == checkable)
        return;

    m_isCheckable = checkable;
    recreateItemClones(this);
    m_data->commit();
}

void HNMenuItem::setChecked(bool isChecked)
{
    m_checked = isChecked;

    for (ItemClone *iClone : clones)
        if (auto *t = dynamic_cast<HNToggle*>(iClone->object.get()))
            t->setChecked(isChecked);

    m_data->commitNow(); // toggle state is latency-sensitive

}

void HNMenuItem::setHasExclusiveGroup(bool hasExclusiveGroup)
{
    if (m_exclusive == hasExclusiveGroup)
        return;

    m_exclusive = hasExclusiveGroup;

    for (ItemClone *iClone : clones)
        if (auto *t = dynamic_cast<HNToggle*>(iClone->object.get()))
            t->setStyle(hasExclusiveGroup ? HNToggle::Style::Radio : HNToggle::Style::Check);

    m_data->commit();
}

void HNMenuItem::setEnabled(bool enabled)
{
    m_enabled = enabled;

    if (menu)
        menu->setEnabled(enabled);

    for (ItemClone *iClone : clones)
        if (auto *e = dynamic_cast<HNWithEnabled*>(iClone->object.get()))
            e->setEnabled(enabled);

    m_data->commit();
}

void HNMenuItem::setIconSize(int)
{
}

void HNMenuItem::setTag(quintptr tag)
{
    m_tag = tag;
}

quintptr HNMenuItem::tag() const
{
    return m_tag;
}

ItemClone *HNMenuItem::createClone()
{
    ItemClone *clone = new ItemClone;
    clone->object = makeItemObject(this);
    clones.append(clone);
    return clone;
}

std::shared_ptr<HNClient> HNMenuItem::heaven() const
{
    return m_data->heaven;
}

QT_END_NAMESPACE
