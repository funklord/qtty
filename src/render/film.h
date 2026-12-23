// qtty/src/render/film.h -- a film's frame in the shape of the widget it is
// shown in.
#pragma once

#include <QImage>

namespace Qtty {

// With black either side or cut, as QVideoWidget's aspectRatioMode says, in a
// picture as fine as the film -- and never finer than a terminal could show
// it, which is what bounds one far from the film's own shape.
QImage film_in_shape(const QImage &film, const QSize &widget,
                     Qt::AspectRatioMode mode);

} // namespace Qtty
