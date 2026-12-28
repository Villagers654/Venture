"""Check recorded view animation calls against the packaged VR framework."""

from pathlib import Path
import sys
import zipfile

dex = Path(__file__).resolve().parents[2] / 'tools' / 'dex'
sys.path.insert(0, str(dex))
from class_hierarchy import surface

# The recorded Android API references plus both TranslateAnimation constructors.
# Keep the packaged-jar check independent of local app scans and their inputs.
required = {
    'C android/view/animation/AccelerateDecelerateInterpolator',
    'C android/view/animation/AccelerateInterpolator',
    'C android/view/animation/AlphaAnimation',
    'C android/view/animation/Animation',
    'C android/view/animation/Animation$AnimationListener',
    'C android/view/animation/AnimationSet',
    'C android/view/animation/AnimationUtils',
    'C android/view/animation/AnticipateInterpolator',
    'C android/view/animation/AnticipateOvershootInterpolator',
    'C android/view/animation/BounceInterpolator',
    'C android/view/animation/CycleInterpolator',
    'C android/view/animation/DecelerateInterpolator',
    'C android/view/animation/Interpolator',
    'C android/view/animation/LinearInterpolator',
    'C android/view/animation/OvershootInterpolator',
    'C android/view/animation/PathInterpolator',
    'C android/view/animation/ScaleAnimation',
    'C android/view/animation/Transformation',
    'M android/view/View->clearAnimation:()V',
    'M android/view/View->getAnimation:()Landroid/view/animation/Animation;',
    'M android/view/View->postInvalidateOnAnimation:()V',
    'M android/view/View->postInvalidateOnAnimation:(IIII)V',
    'M android/view/View->startAnimation:(Landroid/view/animation/Animation;)V',
    'M android/view/animation/AccelerateDecelerateInterpolator-><init>:()V',
    'M android/view/animation/AccelerateInterpolator-><init>:()V',
    'M android/view/animation/AccelerateInterpolator-><init>:(F)V',
    'M android/view/animation/AccelerateInterpolator-><init>:(Landroid/content/Context;Landroid/util/AttributeSet;)V',
    'M android/view/animation/AlphaAnimation-><init>:(FF)V',
    'M android/view/animation/AlphaAnimation->setDuration:(J)V',
    'M android/view/animation/AlphaAnimation->setInterpolator:(Landroid/view/animation/Interpolator;)V',
    'M android/view/animation/Animation$AnimationListener->onAnimationEnd:(Landroid/view/animation/Animation;)V',
    'M android/view/animation/Animation$AnimationListener->onAnimationRepeat:(Landroid/view/animation/Animation;)V',
    'M android/view/animation/Animation$AnimationListener->onAnimationStart:(Landroid/view/animation/Animation;)V',
    'M android/view/animation/Animation-><init>:()V',
    'M android/view/animation/Animation->cancel:()V',
    'M android/view/animation/Animation->hasEnded:()Z',
    'M android/view/animation/Animation->hasStarted:()Z',
    'M android/view/animation/Animation->reset:()V',
    'M android/view/animation/Animation->setAnimationListener:(Landroid/view/animation/Animation$AnimationListener;)V',
    'M android/view/animation/Animation->setDuration:(J)V',
    'M android/view/animation/Animation->setInterpolator:(Landroid/view/animation/Interpolator;)V',
    'M android/view/animation/Animation->start:()V',
    'M android/view/animation/AnimationSet-><init>:(Z)V',
    'M android/view/animation/AnimationSet->addAnimation:(Landroid/view/animation/Animation;)V',
    'M android/view/animation/AnimationSet->getAnimations:()Ljava/util/List;',
    'M android/view/animation/AnimationSet->getTransformation:(JLandroid/view/animation/Transformation;)Z',
    'M android/view/animation/AnimationSet->getTransformation:(JLandroid/view/animation/Transformation;F)Z',
    'M android/view/animation/AnimationUtils->currentAnimationTimeMillis:()J',
    'M android/view/animation/AnimationUtils->loadAnimation:(Landroid/content/Context;I)Landroid/view/animation/Animation;',
    'M android/view/animation/AnimationUtils->loadInterpolator:(Landroid/content/Context;I)Landroid/view/animation/Interpolator;',
    'M android/view/animation/AnticipateInterpolator-><init>:()V',
    'M android/view/animation/AnticipateInterpolator-><init>:(Landroid/content/Context;Landroid/util/AttributeSet;)V',
    'M android/view/animation/AnticipateOvershootInterpolator-><init>:(Landroid/content/Context;Landroid/util/AttributeSet;)V',
    'M android/view/animation/BounceInterpolator-><init>:()V',
    'M android/view/animation/CycleInterpolator-><init>:(Landroid/content/Context;Landroid/util/AttributeSet;)V',
    'M android/view/animation/DecelerateInterpolator-><init>:()V',
    'M android/view/animation/DecelerateInterpolator-><init>:(F)V',
    'M android/view/animation/DecelerateInterpolator-><init>:(Landroid/content/Context;Landroid/util/AttributeSet;)V',
    'M android/view/animation/Interpolator->getInterpolation:(F)F',
    'M android/view/animation/LinearInterpolator-><init>:()V',
    'M android/view/animation/OvershootInterpolator-><init>:()V',
    'M android/view/animation/OvershootInterpolator-><init>:(Landroid/content/Context;Landroid/util/AttributeSet;)V',
    'M android/view/animation/PathInterpolator-><init>:(FF)V',
    'M android/view/animation/PathInterpolator-><init>:(FFFF)V',
    'M android/view/animation/PathInterpolator-><init>:(Landroid/graphics/Path;)V',
    'M android/view/animation/ScaleAnimation-><init>:(FFFFIFIF)V',
    'M android/view/animation/ScaleAnimation->setDuration:(J)V',
    'M android/view/animation/ScaleAnimation->setInterpolator:(Landroid/view/animation/Interpolator;)V',
    'M android/view/animation/TranslateAnimation-><init>:(FFFF)V',
    'M android/view/animation/TranslateAnimation-><init>:(IFIFIFIF)V',
    'M android/widget/ImageView->clearAnimation:()V',
    'M android/widget/ImageView->getAnimation:()Landroid/view/animation/Animation;',
    'M android/widget/ImageView->onAnimationEnd:()V',
    'M android/widget/ImageView->onAnimationStart:()V',
    'M android/widget/ImageView->startAnimation:(Landroid/view/animation/Animation;)V',
}


def resolve(owner, signature, kind, classes, seen=None):
    if seen is None:
        seen = set()
    if owner in seen or owner not in classes:
        return None
    seen.add(owner)
    if signature in classes[owner][kind]:
        return owner
    if signature[0] not in ('<init>', '<clinit>'):
        for parent in classes[owner]['parents']:
            match = resolve(parent, signature, kind, classes, seen)
            if match:
                return match
    return None


with zipfile.ZipFile(sys.argv[1]) as jar:
    classes = {name[:-6]: surface(jar.read(name)) for name in jar.namelist()
               if name.startswith(('android/view/', 'android/widget/', 'android/animation/'))
               and name.endswith('.class')}

missing = []
for gap in sorted(required):
    owner, _, member = gap[2:].partition('->')
    if owner not in classes or not classes[owner]['flags'] & 1:
        missing.append(gap)
    elif member:
        kind = 'methods' if gap.startswith('M ') else 'fields'
        signature = tuple(member.split(':', 1))
        provider = resolve(owner, signature, kind, classes)
        if not provider or not classes[provider][kind][signature] & 0x5:  # public or protected
            missing.append(gap)
if missing:
    sys.exit('Missing view animation API:\n' + '\n'.join(missing))
print(f'Checked {len(required)} view animation API references')
